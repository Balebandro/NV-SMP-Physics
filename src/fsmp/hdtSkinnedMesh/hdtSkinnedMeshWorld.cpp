#include "hdtSkinnedMeshWorld.h"
#include "hdtBoneScaleConstraint.h"
#include "hdtDispatcher.h"
#include "hdtSkinnedMeshAlgorithm.h"
#include "hdtSkyrimPhysicsWorld.h"
#include "hdtSkyrimSystem.h"
#include <algorithm>
#include <cmath>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace hdt
{
	namespace
	{
		int initBulletTbbAndGetThreadCount()
		{
			auto* scheduler = btGetTBBTaskScheduler();
			// NV SMP Physics: Bullet is built without TBB for New Vegas; its sequential scheduler then.
			if (!scheduler)
				scheduler = btGetSequentialTaskScheduler();
			btSetTaskScheduler(scheduler);

			int concurrency = std::max(1, scheduler->getMaxNumThreads());

			logger::info("Physics simulation is using {} threads", concurrency);

			return concurrency;
		}
	}

	SkinnedMeshWorld::SkinnedMeshWorld() :
		btDiscreteDynamicsWorldMt(
			nullptr,
			nullptr,
			// Pool of regular sequential solvers one per hardware thread.
			// Each island gets dispatched to a free solver on any thread.
			new btConstraintSolverPoolMt(
				initBulletTbbAndGetThreadCount()),
			nullptr,  // no Mt solver, avoids btBatchedConstraints entirely (we are not designed for that yet)
			nullptr)
	{
		m_windSpeed = _mm_setzero_ps();

		auto collisionConfiguration = new btDefaultCollisionConfiguration;
		auto collisionDispatcher = new CollisionDispatcher(collisionConfiguration);

		m_dispatcher1 = collisionDispatcher;
		m_broadphasePairCache = new btDbvtBroadphase();
	}

	SkinnedMeshWorld::~SkinnedMeshWorld()
	{
		for (auto system : m_systems) {
			for (int i = 0; i < system->m_meshes.size(); ++i)
				removeCollisionObject(system->m_meshes[i].get());

			for (int i = 0; i < system->m_constraints.size(); ++i)
				if (system->m_constraints[i]->m_constraint)
					removeConstraint(system->m_constraints[i]->m_constraint);

			for (int i = 0; i < system->m_bones.size(); ++i)
				removeRigidBody(&system->m_bones[i]->m_rig);

			for (auto i : system->m_constraintGroups)
				for (auto j : i->m_constraints)
					if (j->m_constraint)
						removeConstraint(j->m_constraint);
		}

		m_systems.clear();

		auto solver = m_constraintSolver;
		m_constraintSolver = nullptr;
		delete solver;
	}

	void SkinnedMeshWorld::addSkinnedMeshSystem(SkinnedMeshSystem* system)
	{
		if (std::find(m_systems.begin(), m_systems.end(), system) != m_systems.end()) {
			return;
		}

		m_systems.push_back(hdt::make_smart(system));
		for (int i = 0; i < system->m_meshes.size(); ++i) {
			addCollisionObject(system->m_meshes[i].get(), 1, 1);
		}

		for (int i = 0; i < system->m_bones.size(); ++i) {
			system->m_bones[i]->m_rig.setActivationState(DISABLE_DEACTIVATION);
			// 0,0 mask disables the collision of this object on Bullet. New Vegas: bones whose shape collides go in
			// group 2, which pairs only with itself (the skinned meshes are group 1).
			if (system->m_bones[i]->m_shapeCollides)
				addRigidBody(&system->m_bones[i]->m_rig, 2, 2);
			else
				addRigidBody(&system->m_bones[i]->m_rig, 0, 0);
		}

		for (auto i : system->m_constraintGroups)
			for (auto j : i->m_constraints)
				addConstraint(j->m_constraint, true);

		for (int i = 0; i < system->m_constraints.size(); ++i)
			addConstraint(system->m_constraints[i]->m_constraint, true);

		// -10 allows RESET_PHYSICS down the calls. But equality with a float?...
		system->readTransform(system->prepareForRead(RESET_PHYSICS));

		system->m_world = this;
	}

	void SkinnedMeshWorld::removeSkinnedMeshSystem(SkinnedMeshSystem* system)
	{
		auto idx = std::find(m_systems.begin(), m_systems.end(), system);
		if (idx == m_systems.end())
			return;

		for (auto i : system->m_constraintGroups)
			for (auto j : i->m_constraints)
				if (j->m_constraint)
					removeConstraint(j->m_constraint);

		for (int i = 0; i < system->m_meshes.size(); ++i)
			removeCollisionObject(system->m_meshes[i].get());
		for (int i = 0; i < system->m_constraints.size(); ++i)
			if (system->m_constraints[i]->m_constraint)
				removeConstraint(system->m_constraints[i]->m_constraint);
		for (int i = 0; i < system->m_bones.size(); ++i)
			removeRigidBody(&system->m_bones[i]->m_rig);

		std::swap(*idx, m_systems.back());
		m_systems.pop_back();

		system->m_world = nullptr;
	}

	void SkinnedMeshWorld::updateConstraintsForBone(SkinnedMeshBone* bone)
	{
		if (!bone)
			return;

		int numConstraints = int(m_constraints.size());
		for (int i = 0; i < numConstraints; i++) {
			btTypedConstraint* constraint = m_constraints[i];

			if (&constraint->getRigidBodyA() == &bone->m_rig ||
				&constraint->getRigidBodyB() == &bone->m_rig) {
				bool bothKinematic = constraint->getRigidBodyA().isStaticOrKinematicObject() &&
				                     constraint->getRigidBodyB().isStaticOrKinematicObject();

				constraint->setEnabled(!bothKinematic);
			}
		}
	}

	int SkinnedMeshWorld::stepSimulation(btScalar remainingTimeStep, int, btScalar fixedTimeStep)
	{
		applyGravity();
		if (hdt::SkyrimPhysicsWorld::get()->m_enableWind)
			applyWind(remainingTimeStep);

		// For the sake of the bullet library, we don't manage a step that would be lower than a 300Hz frame.
		// Review this when (screens / Skyrim) will allow 300Hz+.
		// Note: We are taking a final variable-sized step for the remaining time.
		// Because Bullet's constraint solvers (ERP/CFM) are sensitive to delta-time,
		// this variable tick can cause constraints to behave a bit differently
		// (appearing more stiff or damping differently at various framerates).
		constexpr auto minPossiblePeriod = 1.0f / 300.0f;

		// New Vegas: the frame's step count first, so each step knows whether one follows (m_collideOncePerFrame).
		int steps = 0;
		btScalar left = remainingTimeStep;
		for (; left > fixedTimeStep; left -= fixedTimeStep) ++steps;   // the same subtractions as the loop below
		if (left > minPossiblePeriod) ++steps;
		int done = 0;
		auto step = [&](btScalar timeStep) {
			m_reuseContacts = m_collideOncePerFrame && done > 0;
			m_keepContacts = m_collideOncePerFrame && done + 1 < steps;
			internalSingleStepSimulation(timeStep);
			++done;
		};

		while (remainingTimeStep > fixedTimeStep) {
			step(fixedTimeStep);
			remainingTimeStep -= fixedTimeStep;
		}

		if (remainingTimeStep > minPossiblePeriod)
			step(remainingTimeStep);
		m_reuseContacts = m_keepContacts = false;
		clearForces();
		{   // TEMP: crossings pushed back out, logged as they double
			extern std::atomic<long> g_tempCrossings, g_tempPrevPairs, g_tempAllPairs;
			static long next = 1;
			const long c = g_tempCrossings.load();
			if (c >= next) { logger::info("TEMP crossings pushed back out: {} (pairs with earlier positions {} of {})", c, g_tempPrevPairs.load(), g_tempAllPairs.load()); while (next <= c) next *= 2; }
		}

		_bodies.clear();
		_shapes.clear();

		return 0;
	}

	// --Todo: This, and the systems related to it, can be optimized a bit more. I WILL BE BACK...
	// This optimizes Bullet's broadphase by removing tons of redudent work. We don't use persistent manifolds,
	// we don't have static objects, etc..
	// HOWEVER: If we ever add non-skinned Bullet collision objects, or make (0,0) bodies participate in
	// broadphase queries/collision, this optimization must be revisited.
	void SkinnedMeshWorld::performDiscreteCollisionDetection()
	{
		BT_PROFILE("performDiscreteCollisionDetection");
		++SkinnedMeshBody::s_collisionPass;

		{
		NVSMP_PROF(BonesAndBounds);
		for (auto& system : m_systems) {
			system->internalUpdate();
		}
		}

		if (!m_collisionsEnabled)
			return;

		// New Vegas: a later step of the frame keeps the first step's contacts, refreshed to where their bodies are
		// now (points that separated past the breaking threshold are dropped).
		if (m_reuseContacts) {
			auto* dispatcher = static_cast<CollisionDispatcher*>(m_dispatcher1);
			for (int i = 0; i < dispatcher->getNumManifolds(); ++i) {
				btPersistentManifold* manifold = dispatcher->getManifoldByIndexInternal(i);
				manifold->refreshContactPoints(manifold->getBody0()->getWorldTransform(), manifold->getBody1()->getWorldTransform());
			}
			return;
		}

		btDispatcherInfo& dispatchInfo = getDispatchInfo();
		{
		NVSMP_PROF(Broadphase);

		for (int i = 0; i < m_collisionObjects.size(); i++) {
			btCollisionObject* colObj = m_collisionObjects[i];
			btBroadphaseProxy* proxy = colObj->getBroadphaseHandle();

			if (proxy->m_collisionFilterGroup == 0 && proxy->m_collisionFilterMask == 0)
				continue;

			btVector3 minAabb, maxAabb;
			colObj->getCollisionShape()->getAabb(colObj->getWorldTransform(), minAabb, maxAabb);

			m_broadphasePairCache->setAabb(proxy, minAabb, maxAabb, m_dispatcher1);
		}

		m_broadphasePairCache->calculateOverlappingPairs(m_dispatcher1);
		}
		NVSMP_PROF(Narrowphase);

		if (m_dispatcher1) {
			m_dispatcher1->dispatchAllCollisionPairs(m_broadphasePairCache->getOverlappingPairCache(), dispatchInfo, m_dispatcher1);
		}
	}

	void SkinnedMeshWorld::applyGravity()
	{
		for (auto& i : m_systems) {
			for (auto& j : i->m_bones) {
				auto body = &j->m_rig;
				if (!body->isStaticOrKinematicObject() && !(body->getFlags() & BT_DISABLE_WORLD_GRAVITY)) {
					body->setGravity(m_gravity * j->m_gravityFactor);
				}
			}
		}

		btDiscreteDynamicsWorldMt::applyGravity();
	}

	void SkinnedMeshWorld::applyWind(btScalar timeStep)
	{
		constexpr btScalar kMaxFrameStep = 0.1f;
		constexpr btScalar kTimeWrap = 4096.0f;
		constexpr btScalar kResponseToBodyVelocity = 0.08f;
		constexpr btScalar kGustSpeedPerForce = 7.0f;
		constexpr btScalar kMinGustSpeed = 180.0f;
		constexpr btScalar kMaxGustSpeed = 1200.0f;
		constexpr btScalar kCrosswindTimeScale = 0.004f;
		constexpr btScalar kVerticalPhaseScale = 0.006f;
		constexpr btScalar kPressureCenterOffset = 0.8f;

		BT_PROFILE("HDTSMP_applyWind");

		const btScalar windMagnitude = m_windSpeed.length();
		if (btFuzzyZero(windMagnitude))
			return;

		m_windTime += clampScalar(timeStep, 0.0f, kMaxFrameStep);
		if (m_windTime > kTimeWrap)
			m_windTime -= kTimeWrap;

		const btVector3 windDirection = m_windSpeed / windMagnitude;
		const btVector3 up(0.0f, 0.0f, 1.0f);
		btVector3 side = windDirection.cross(up);
		if (btFuzzyZero(side.length2())) {
			side = btVector3(1.0f, 0.0f, 0.0f);
		} else {
			side.normalize();
		}

		const btScalar gustSpeed = clampScalar(windMagnitude * kGustSpeedPerForce, kMinGustSpeed, kMaxGustSpeed);

		for (auto& i : m_systems) {
			auto system = static_cast<SkyrimSystem*>(i.get());
			if (btFuzzyZero(system->m_windFactor))  // skip any systems that aren't affected by wind
				continue;
			for (auto& j : i->m_bones) {
				auto body = &j->m_rig;
				if (body->isStaticOrKinematicObject() || btFuzzyZero(j->m_windFactor))
					continue;

				const btScalar windFactor = j->m_windFactor * system->m_windFactor;
				const btVector3 origin = body->getWorldTransform().getOrigin();
				// Move gust phases downwind so stronger wind carries the same gust across bones faster
				const btScalar advectedTime = m_windTime - origin.dot(windDirection) / gustSpeed - origin.dot(side) * kCrosswindTimeScale;
				const btScalar verticalPhase = origin.getZ() * kVerticalPhaseScale;

				const btScalar longGust = std::sin(advectedTime * 0.55f + verticalPhase * 0.35f);
				const btScalar midGust = std::sin(advectedTime * 1.35f + verticalPhase + longGust * 0.5f);
				const btScalar flutter = std::sin(advectedTime * 4.15f + verticalPhase * 2.2f + midGust);
				const btScalar gustPulse = 0.5f + 0.5f * std::sin(advectedTime * 0.85f + verticalPhase * 0.6f);
				const btScalar gustBurst = gustPulse * gustPulse;
				const btScalar gustScale = clampScalar(0.68f + longGust * 0.18f + midGust * 0.12f + flutter * 0.06f + gustBurst * 0.45f, 0.35f, 1.55f);

				const btScalar relativeScale = clampScalar((m_windSpeed - body->getLinearVelocity() * kResponseToBodyVelocity).dot(windDirection) / windMagnitude,
					0.0f,
					1.4f);

				const btScalar baseMagnitude = windMagnitude * windFactor;
				const btScalar sidewaysFlutter = (midGust * 0.13f + flutter * 0.06f + gustBurst * 0.04f) * baseMagnitude;
				const btScalar verticalFlutter = (std::sin(advectedTime * 1.9f + verticalPhase * 1.4f) * 0.018f + flutter * 0.01f) * baseMagnitude;

				const btVector3 windForce =
					m_windSpeed * windFactor * gustScale * relativeScale +
					side * sidewaysFlutter +
					up * verticalFlutter;

				const btVector3 pressureOffset = (side * midGust + up * (0.35f + flutter * 0.25f)) * kPressureCenterOffset;
				body->applyForce(windForce, pressureOffset);
			}
		}
	}

	void SkinnedMeshWorld::predictUnconstraintMotion(btScalar timeStep)
	{
		NVSMP_PROF(Integrate);
		struct UpdaterPredictUnconstraintMotion : public btIParallelForBody
		{
			btScalar timeStep;
			btRigidBody** rigidBodies;

			void forLoop(int iBegin, int iEnd) const BT_OVERRIDE
			{
				for (int i = iBegin; i < iEnd; ++i) {
					btRigidBody* body = rigidBodies[i];

					// not realistic, just an approximate
					if (!body->isStaticOrKinematicObject())
						body->applyDamping(timeStep);

					body->predictIntegratedTransform(timeStep, body->getInterpolationWorldTransform());
				}
			}
		};

		if (m_nonStaticRigidBodies.size() > 0) {
			UpdaterPredictUnconstraintMotion update;
			update.timeStep = timeStep;
			update.rigidBodies = &m_nonStaticRigidBodies[0];

			const int grainSize = 100;
			btParallelFor(0, m_nonStaticRigidBodies.size(), grainSize, update);
		}
	}

	void SkinnedMeshWorld::integrateTransforms(btScalar timeStep)
	{
		NVSMP_PROF(Integrate);
		for (int i = 0; i < m_collisionObjects.size(); ++i) {
			auto body = m_collisionObjects[i];
			if (body->isKinematicObject()) {
				btTransformUtil::integrateTransform(
					body->getWorldTransform(),
					body->getInterpolationLinearVelocity(),
					body->getInterpolationAngularVelocity(),
					timeStep,
					body->getInterpolationWorldTransform());
				body->setWorldTransform(body->getInterpolationWorldTransform());
			}
		}

		btVector3 limitMin(-1e+9f, -1e+9f, -1e+9f);
		btVector3 limitMax(1e+9f, 1e+9f, 1e+9f);
		for (int i = 0; i < m_nonStaticRigidBodies.size(); i++) {
			btRigidBody* body = m_nonStaticRigidBodies[i];
			auto lv = body->getLinearVelocity();
			lv.setMax(limitMin);
			lv.setMin(limitMax);
			body->setLinearVelocity(lv);

			auto av = body->getAngularVelocity();
			av.setMax(limitMin);
			av.setMin(limitMax);
			body->setAngularVelocity(av);
		}

		// New Vegas: no CCD motion clamping (see createPredictiveContacts): a body stopped short of its step at what its
		// sweep hit, after the solver, while the bodies jointed to it move the whole step, tore a chain apart at every touch.
		auto& dispatchInfo = getDispatchInfo();
		const bool continuous = dispatchInfo.m_useContinuous;
		dispatchInfo.m_useContinuous = false;
		btDiscreteDynamicsWorldMt::integrateTransforms(timeStep);
		dispatchInfo.m_useContinuous = continuous;
	}

	// New Vegas: continuous collision (CCD bodies, <ccd>1</ccd> or a rigid piece) as Bullet's predictive contacts: a body
	// whose step would carry it into a shape gets a contact there before the solver, solved with its joints, so it stops
	// at the surface and its chain holds together (integrateTransforms does not clamp). Their manifolds are the
	// dispatcher's, which solveConstraints frees with all the others each step: then the list is only forgotten here
	// (releasing them again faulted, and the step guard turned the physics off). Kept contacts (a step that keeps them
	// for the next, m_keepContacts) are still the dispatcher's, and are released as Bullet does.
	void SkinnedMeshWorld::createPredictiveContacts(btScalar timeStep)
	{
		if (m_predictiveFreed)
			m_predictiveManifolds.clear();
		else
			releasePredictiveContacts();
		m_predictiveFreed = false;
		if (m_nonStaticRigidBodies.size() > 0)
			createPredictiveContactsInternal(&m_nonStaticRigidBodies[0], m_nonStaticRigidBodies.size(), timeStep);
	}

	void SkinnedMeshWorld::calculateSimulationIslands()
	{
		BT_PROFILE("calculateSimulationIslands");
		getSimulationIslandManager()->updateActivationState(getCollisionWorld(), getCollisionWorld()->getDispatcher());

		auto unionFind = &getSimulationIslandManager()->getUnionFind();

		for (int i = 0; i < m_predictiveManifolds.size(); i++) {
			btPersistentManifold* manifold = m_predictiveManifolds[i];
			const btCollisionObject* colObj0 = manifold->getBody0();
			const btCollisionObject* colObj1 = manifold->getBody1();
			if (((colObj0) && (!(colObj0)->isStaticOrKinematicObject())) &&
				((colObj1) && (!(colObj1)->isStaticOrKinematicObject()))) {
				unionFind->unite((colObj0)->getIslandTag(), (colObj1)->getIslandTag());
			}
		}

		int numConstraints = int(m_constraints.size());
		for (int i = 0; i < numConstraints; i++) {
			btTypedConstraint* constraint = m_constraints[i];
			if (constraint->isEnabled()) {
				const btRigidBody* colObj0 = &constraint->getRigidBodyA();
				const btRigidBody* colObj1 = &constraint->getRigidBodyB();
				if (((colObj0) && (!(colObj0)->isStaticOrKinematicObject())) &&
					((colObj1) && (!(colObj1)->isStaticOrKinematicObject()))) {
					unionFind->unite((colObj0)->getIslandTag(), (colObj1)->getIslandTag());
				}
			}
		}

		// If two dynamic bones are colliding, they MUST be processed by the same island! Without this the solver will cause an
		// EXCEPTION_ACCESS_VIOLATION reading m_tmpSolverBodyPool :(
		btDispatcher* dispatcher = getCollisionWorld()->getDispatcher();
		int numManifolds = dispatcher->getNumManifolds();
		for (int i = 0; i < numManifolds; i++) {
			btPersistentManifold* manifold = dispatcher->getManifoldByIndexInternal(i);

			// Only unite if they are actively generating contact points
			if (manifold->getNumContacts() > 0) {
				const btCollisionObject* colObj0 = static_cast<const btCollisionObject*>(manifold->getBody0());
				const btCollisionObject* colObj1 = static_cast<const btCollisionObject*>(manifold->getBody1());

				if (((colObj0) && (!(colObj0)->isStaticOrKinematicObject())) &&
					((colObj1) && (!(colObj1)->isStaticOrKinematicObject()))) {
					unionFind->unite((colObj0)->getIslandTag(), (colObj1)->getIslandTag());
				}
			}
		}

		getSimulationIslandManager()->storeIslandActivationState(getCollisionWorld());
	}

	// Island-based constraint solving...
	// btDiscreteDynamicsWorldMt::solveConstraints decomposes the world into independent
	// simulation islands and dispatches each to a solver from the pool on separate threads.
	void SkinnedMeshWorld::solveConstraints(btContactSolverInfo& solverInfo)
	{
		NVSMP_PROF(Solve);
		BT_PROFILE("solveConstraints");
		if (!m_collisionObjects.size())
			return;

		// Kinematic objects should never be able to collide, or move. Because: They're kinematic?
		// This avoids broken configs, API misuse - etc. Better to check it every cycle for safety
		for (int i = 0; i < m_constraints.size(); i++) {
			btTypedConstraint* constraint = m_constraints[i];
			if (constraint->isEnabled()) {
				if (constraint->getRigidBodyA().isStaticOrKinematicObject() &&
					constraint->getRigidBodyB().isStaticOrKinematicObject()) {
					constraint->setEnabled(false);
				}
			}
		}

		contactsFound();   // New Vegas: the step's contacts, before the solver takes their approach out
		btDiscreteDynamicsWorldMt::solveConstraints(solverInfo);

		// New Vegas: the next step of this frame reuses these contacts (m_collideOncePerFrame).
		if (m_keepContacts)
			return;

		// New Vegas: bone shape pairs got Bullet collision algorithms (each owning a manifold) from the near callback.
		// Every manifold is freed below, so the algorithms go first (they release their own manifolds) and are made
		// afresh next step; else they would keep pointers to freed manifolds.
		{
			auto* pairs = m_broadphasePairCache->getOverlappingPairCache();
			for (int i = 0; i < pairs->getNumOverlappingPairs(); ++i) {
				btBroadphasePair& pair = pairs->getOverlappingPairArrayPtr()[i];
				if (pair.m_algorithm)
					pairs->cleanOverlappingPair(pair, m_dispatcher1);
			}
		}

		// the HDT manifolds are still recreated every frame, clear to prevent stale data.
		static_cast<CollisionDispatcher*>(m_dispatcher1)->clearAllManifold();
		m_predictiveFreed = true;
	}
}
