#pragma once

#include "hdtAABB.h"
#include "hdtBulletHelper.h"
#include "hdtSkinnedMeshBone.h"
#include "hdtVertex.h"

#include <BulletCollision/Gimpact/btBoxCollision.h>

namespace hdt
{
	class SkinnedMeshShape;

	class SkinnedMeshBody :
		public btCollisionObject,
		public RE::BSIntrusiveRefCounted
	{
	public:
		using btCollisionObject::operator new;
		using btCollisionObject::operator delete;
		using btCollisionObject::operator new[];
		using btCollisionObject::operator delete[];

	public:
		SkinnedMeshBody();
		virtual ~SkinnedMeshBody();

		struct CollisionShape : public btCollisionShape  // a shape only used for markout
		{
			CollisionShape() :
				m_aabb(_mm_setzero_ps(), _mm_setzero_ps()) { m_shapeType = CUSTOM_CONCAVE_SHAPE_TYPE; }

			Aabb m_aabb;

			void getAabb([[maybe_unused]] const btTransform& t, btVector3& aabbMin, btVector3& aabbMax) const override
			{
				aabbMin = m_aabb.m_min;
				aabbMax = m_aabb.m_max;
			}

			void setLocalScaling([[maybe_unused]] const btVector3& scaling) override
			{
			}

			const btVector3& getLocalScaling() const override
			{
				static const btVector3 ret(1, 1, 1);
				return ret;
			}

			void calculateLocalInertia([[maybe_unused]] btScalar mass, [[maybe_unused]] btVector3& inertia) const override
			{
			}

			const char* getName() const override { return "btSkinnedMeshBody"; }
			btScalar getMargin() const override { return 0; }

			void setMargin([[maybe_unused]] btScalar m) override
			{
			}
		} m_bulletShape;

		struct SkinnedBone
		{
			btMatrix4x3T vertexToBone;
			BoundingSphere localBoundingSphere;
			BoundingSphere worldBoundingSphere;
			SkinnedMeshBone* ptr = nullptr;
			float weightThreshold;
			bool isKinematic;
		};

		RE::BSFixedString m_name;

		//		int m_priority;
		bool m_isKinematic;
		bool m_lodNoCollide = false;   // New Vegas: its actor is past the collision distance: in no collision pair
		const void* m_isolation = nullptr;   // New Vegas: as SkinnedMeshBone::m_isolation, for bodies
		bool m_useBoundingSphere;
		RE::BSTSmartPointer<SkinnedMeshShape> m_shape;

		int addBone(SkinnedMeshBone* bone, const btQsTransform& verticesToBone, const BoundingSphere& boundingSphere);

		void finishBuild();
		virtual void internalUpdate();

		std::vector<SkinnedBone> m_skinnedBones;
		std::vector<Bone> m_bones;

		std::vector<Vertex> m_vertices;
		std::vector<VertexPos> m_vpos;
		// New Vegas: per vertex, margin added to a triangle shape's own where its proxy lies inside the mesh it stands for
		// (SkyrimSystemCreator::coverWithProxies; empty: none).
		std::vector<float> m_coverMargin;
		// New Vegas: the positions of the collision pass before (m_vposPass - 1 or earlier: m_vposPrevPass says which), so a
		// triangle shape can tell a vertex it moved through (see CollisionChecker<PerTriangleShape>). 0: none yet.
		std::vector<VertexPos> m_vposPrev;
		uint32_t m_vposPass = 0, m_vposPrevPass = 0;
		static uint32_t s_collisionPass;   // the collision pass now (SkinnedMeshWorld::performDiscreteCollisionDetection)

		std::vector<RE::BSFixedString> m_tags;
		std::unordered_set<RE::BSFixedString> m_canCollideWithTags;
		std::unordered_set<RE::BSFixedString> m_noCollideWithTags;
		std::unordered_set<SkinnedMeshBone*> m_canCollideWithBones;
		std::unordered_set<SkinnedMeshBone*> m_noCollideWithBones;

		float flexible(const Vertex& v);

		bool canCollideWith(const SkinnedMeshBone* bone) const
		{
			if (!m_canCollideWithBones.empty()) {
				return m_canCollideWithBones.contains(const_cast<SkinnedMeshBone*>(bone));
			}
			return !m_noCollideWithBones.contains(const_cast<SkinnedMeshBone*>(bone));
		}

		virtual bool canCollideWith(const SkinnedMeshBody* body) const;

		void updateBoundingSphereAabb();
		bool isBoundingSphereCollided(SkinnedMeshBody* rhs);
	};
}
