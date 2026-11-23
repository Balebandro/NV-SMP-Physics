// dismembertest: a severed limb as Fallout New Vegas makes one, on an item with SMP physics, outside the game.
//
//   dismembertest item.nif physics.xml skeleton.nif [limb] [mode]
//
// limb: the game's limb number (pLimbEnumNames 0x1196D6C): 3 LeftArm1, 5 RightArm1, 7 LeftLeg1 (default), 10 RightLeg1.
// mode: game  - the game alone after the cut (no plugin step on the limb)
//       old   - the plugin before 2026-11-23: it found the cloned item as a new SMP item and built physics on it
//       hold  - the plugin as of 2026-11-23 09:14: no physics on the limb, every slot not on a limb bone held at rest on it
//
// The item is built with the plugin's real builder and world, stands one second, and is then cut as the game cuts it:
//   Actor::DismemberLimb 0x8B5D30: the damage node's subtree cloned under a new node "DismemberedLimbN <limb>" on the actor's
//     root, at the damage node's place;
//   Actor::HideDismemberedLimb 0x8B6380: the item cloned (its skin's slots kept as they were), attached beside the limb's
//     bones, and BipedAnim::AttachToSkeleton 0x4ADE40 rebinds each slot by name under the limb's bones, a name not found
//     there going to the limb's root.
// Then two seconds of ragdoll: the body falls back, the limb flies off spinning. Reported: how far the limb's visible
// vertices (its partitions) end up from where the limb would carry them rigidly, by the bone they are weighted to most.
#include "hdtSkyrimPhysicsWorld.h"
#include "hdtSkyrimSystem.h"
#include "nif.h"
#include "scene.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <unordered_set>

using namespace scene;

namespace nvsmp
{
	bool LogEnabled(LogLevel level) { return level >= LogLevel::Info; }
	void LogLine(LogLevel level, const std::string& text)
	{
		if (level >= LogLevel::Warn || getenv("DISMEMBERTEST_VERBOSE"))
			printf("  [%s] %s\n", level >= LogLevel::Warn ? "warn" : "info", text.c_str());
	}
}

static const char* kLimbNames[15] = { "Torso", "Head1", "Head2", "LeftArm1", "LeftArm2", "RightArm1", "RightArm2", "LeftLeg1", "LeftLeg2",
	"LeftLeg3", "RightLeg1", "RightLeg2", "RightLeg3", "Brain", "Weapon" };
// The damage node of each limb on the human body part data [assumed: the limb's top bone].
static const char* DamageNode(int limb)
{
	switch (limb) {
	case 3: return "Bip01 L UpperArm";
	case 4: return "Bip01 L Forearm";
	case 5: return "Bip01 R UpperArm";
	case 6: return "Bip01 R Forearm";
	case 7: return "Bip01 L Thigh";
	case 8: return "Bip01 L Calf";
	case 10: return "Bip01 R Thigh";
	case 11: return "Bip01 R Calf";
	default: return nullptr;
	}
}

static RE::NiAVObject* FindByName(RE::NiAVObject* obj, const char* name, int depth = 0)
{
	if (!obj || depth > 64) return nullptr;
	if (obj->m_name && !_stricmp(obj->m_name, name)) return obj;
	if (auto* n = obj->AsNode())
		for (uint16_t i = 0; i < n->ChildEnd(); ++i)
			if (auto* f = FindByName(n->children[i], name, depth + 1)) return f;
	return nullptr;
}

// NiObject::Clone of a node subtree (nodes only: the skeleton's bones).
static RE::NiNode* CloneNodes(RE::NiNode* src)
{
	RE::NiNode* n = MakeNode(src->m_name ? src->m_name : "");
	n->local = src->local;
	n->world = src->world;
	for (uint16_t i = 0; i < src->ChildEnd(); ++i)
		if (auto* c = src->children[i] ? src->children[i]->AsNode() : nullptr)
			Attach(n, CloneNodes(c));
	return n;
}

// The item cloned: its node, its shapes (vertex data shared), each skin a copy whose slots point where the original's did.
static RE::NiNode* CloneItem(RE::NiNode* model, std::vector<RE::NiGeometry*>& shapes)
{
	RE::NiNode* n = MakeNode(model->m_name ? model->m_name : "");
	n->extraData = model->extraData;
	n->extraDataCount = model->extraDataCount;
	for (uint16_t i = 0; i < model->ChildEnd(); ++i) {
		auto* g = hdt::castNiGeometry(model->children[i]);
		if (!g) continue;
		auto* copy = (RE::NiGeometry*)malloc(0xC4);
		memcpy(copy, g, 0xC4);
		copy->parent = nullptr;
		if (g->skinInstance) {
			auto* skin = (RE::NiSkinInstance*)malloc(0x34);
			memcpy(skin, g->skinInstance, 0x34);
			skin->bones = (RE::NiAVObject**)calloc(g->skinInstance->boneCount, sizeof(void*));
			memcpy(skin->bones, g->skinInstance->bones, sizeof(void*) * g->skinInstance->boneCount);
			copy->skinInstance = skin;
		}
		Attach(n, copy);
		shapes.push_back(copy);
	}
	return n;
}

// BipedAnim::AttachToSkeleton on one skin: each slot to the node of its name under the limb's bones, else the limb's root.
static void AttachToSkeleton(RE::NiNode* limbBones, RE::NiGeometry* g)
{
	auto* skin = g->skinInstance;
	if (!skin) return;
	for (uint32_t i = 0; i < skin->boneCount; ++i) {
		if (!skin->bones[i]) continue;
		RE::NiAVObject* found = FindByName(limbBones, skin->bones[i]->m_name);
		skin->bones[i] = found ? found : limbBones;
	}
}

// ActorManager's PlaceDroppedBones as the 09:14 fix calls it on a limb (PlaceDroppedBones(limb, limb, nullptr)), copied.
static std::unordered_set<const RE::NiAVObject*> g_waitSet;
static bool IsLiveBone(RE::NiAVObject* node, RE::NiAVObject* actor)
{
	for (RE::NiAVObject* p = node; p; p = p->parent)
		if (p == actor) return true;
	return false;
}
static void PlaceDroppedBones(RE::NiAVObject* obj, RE::NiNode* actor, int depth = 0)
{
	if (!obj || depth > 64) return;
	if (auto* g = hdt::castNiGeometry(obj)) {
		auto* skin = g->skinInstance;
		if (!g->FindStringExtra("SMP Bones") || !skin || !skin->bones || !skin->skinData) return;
		const uint32_t n = skin->skinData->boneCount;
		std::vector<std::string> listed;
		{
			const std::string list = g->SmpBonesList();
			for (size_t at = 0; at < list.size();) {
				size_t end = list.find(';', at);
				if (end == std::string::npos) end = list.size();
				const std::string entry = list.substr(at, end - at);
				if (!entry.empty()) listed.push_back(entry.substr(0, entry.find('|')));
				at = end + 1;
			}
			if (listed.size() != n) listed.clear();
		}
		std::vector<RE::NiAVObject*> nodes(n, nullptr), skeleton(n, nullptr);
		int reference = -1;
		bool liveReference = false;
		for (uint32_t i = 0; i < n; ++i) {
			RE::NiAVObject* slot = skin->bones[i];
			if (!slot) continue;
			const char* name = slot->m_name;
			bool nameMatches = true;
			if (!listed.empty() && !listed[i].empty()) { nameMatches = name && _stricmp(name, listed[i].c_str()) == 0; name = listed[i].c_str(); }
			if (!g_waitSet.count(slot)) {
				if (IsLiveBone(slot, actor) && nameMatches) {
					skeleton[i] = slot;
					if (!liveReference) { reference = (int)i; liveReference = true; }
					continue;
				}
				RE::NiNode* own = MakeNode(name ? name : "SMP Wait");
				g_waitSet.insert(own);
				skin->bones[i] = own;
				slot = own;
			}
			nodes[i] = slot;
			if (name)
				if (RE::NiAVObject* bone = FindByName(actor, name)) {
					skeleton[i] = bone;
					if (reference < 0) reference = (int)i;
				}
		}
		if (reference < 0) return;
		const auto* data = skin->skinData->boneData;
		const RE::NiTransform skinToWorld = skeleton[reference]->world * data[reference].skinToBone;
		for (uint32_t i = 0; i < n; ++i)
			if (nodes[i]) nodes[i]->world = skeleton[i] ? skeleton[i]->world : skinToWorld * data[i].skinToBone.Invert();
		return;
	}
	if (auto* node = obj->AsNode())
		for (uint16_t i = 0; i < node->ChildEnd(); ++i)
			PlaceDroppedBones(node->children[i], actor, depth + 1);
}

int main(int argc, char** argv)
{
	if (argc < 4) {
		printf("usage: dismembertest item.nif physics.xml skeleton.nif [limb] [game|old|hold]\n");
		return 1;
	}
	setvbuf(stdout, nullptr, _IONBF, 0);
	const int limb = argc > 4 ? atoi(argv[4]) : 7;
	const std::string mode = argc > 5 ? argv[5] : "hold";
	const char* damageName = DamageNode(limb);
	if (!damageName) { printf("limb %d: no damage node known\n", limb); return 1; }
	const std::string xmlPath = argv[2];
	scene::gReadFile = [xmlPath](const char*) -> std::string {
		std::ifstream in(xmlPath, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	};

	scene::Item item = scene::Load(argv[1], argv[3]);
	auto& sk = item.skeleton;
	printf("skeleton: %zu bones; item: %zu shapes; physics file: %s; limb %d %s (damage node %s), mode %s\n", sk.bones.size(), item.shapes.size(),
		item.physicsFile.c_str(), limb, kLimbNames[limb], damageName, mode.c_str());

	// Each shape's vertices by body part (BSDismemberSkinInstance partitions), in file order as Load makes the shapes.
	std::vector<std::vector<int>> bodyPart;
	{
		nif::File f;
		f.load(argv[1]);
		for (size_t blk = 0; blk < f.blocks.size(); blk++) {
			const std::string& t = f.typeOf(blk);
			if (t != "NiTriShape" && t != "NiTriStrips") continue;
			nif::Geometry g;
			g.read(f.blocks[blk]);
			std::vector<int> parts;
			if (g.skin >= 0) {
				nif::SkinInstance si;
				si.read(f.blocks[g.skin], f.typeOf(g.skin) == "BSDismemberSkinInstance");
				nif::GeometryData gd;
				gd.read(f.blocks[g.data], f.typeOf(g.data) == "NiTriStripsData");
				parts.assign(gd.vertices.size(), -1);
				if (si.partition >= 0) {
					nif::SkinPartition sp;
					sp.read(f.blocks[si.partition]);
					for (size_t p = 0; p < sp.parts.size(); p++) {
						const int bp = p < si.parts.size() ? si.parts[p].bodyPart : -1;
						if (sp.parts[p].hasVertexMap)
							for (auto v : sp.parts[p].vertexMap) if (v < parts.size()) parts[v] = bp;
					}
				}
			}
			if (getenv("DISMEMBERTEST_DETAIL") && g.skin >= 0) {
				nif::SkinInstance si; si.read(f.blocks[g.skin], f.typeOf(g.skin) == "BSDismemberSkinInstance");
				std::map<int, int> count; for (int p : parts) count[p]++;
				printf("shape %zu partitions:", bodyPart.size()); for (auto& [p, c] : count) printf(" part %d x%d", p, c); printf("\n");
			}
			bodyPart.push_back(parts);
		}
	}

	hdt::DefaultBBP::PhysicsFile_t file{ item.physicsFile, {} };
	hdt::SkyrimSystemCreator creator;
	auto system = creator.createOrUpdateSystem(sk.actor, item.model, &file, {}, nullptr);
	if (!system) { printf("FAIL: no system built\n"); return 2; }
	int dynamic = 0;
	for (auto& b : system->getBones()) dynamic += !b->m_rig.isStaticOrKinematicObject();
	printf("system on the body: %zu bones (%d simulated)\n", system->getBones().size(), dynamic);
	auto* world = hdt::SkyrimPhysicsWorld::get();
	world->addSkinnedMeshSystem(system.get());

	RE::NiNode* damage = sk.bones.count(damageName) ? sk.bones[damageName] : nullptr;
	RE::NiNode* pelvis = sk.bones["Bip01 Pelvis"];
	if (!damage || !pelvis) { printf("FAIL: no %s / pelvis in the skeleton\n", damageName); return 2; }

	const float dt = 1.0f / 60.0f;
	const int cutFrame = 60, frames = 60 + 120;
	RE::NiNode* limbNode = nullptr;   // "DismemberedLimbN <limb>"
	RE::NiNode* limbBones = nullptr;  // the damage node's clone
	RE::NiNode* clone = nullptr;      // the item's clone
	std::vector<RE::NiGeometry*> cloneShapes;
	RE::BSTSmartPointer<hdt::SkyrimSystem> cloneSystem;
	const RE::NiTransform pelvisRest = pelvis->local;
	RE::NiTransform limbStart;
	RE::NiTransform limbAtCut;                       // the limb's root in the world at the cut
	std::vector<std::vector<RE::NiPoint3>> atCut;    // every item vertex in the world the instant before the cut
	bool bad = false;

	for (int frame = 0; frame < frames; frame++) {
		if (frame == cutFrame) {
			// Actor::DismemberLimb: the limb's bones cloned under a new node on the actor's root, at the damage node's place.
			char name[64];
			snprintf(name, sizeof name, "DismemberedLimb%d %s", limb, kLimbNames[limb]);
			limbNode = MakeNode(name);
			Attach(sk.actor, limbNode);
			limbBones = CloneNodes(damage);
			limbBones->local = sk.actor->world.Invert() * damage->world;
			Attach(limbNode, limbBones);
			hdt::updateTransformUpDown(limbNode);
			limbStart = limbBones->local;
			limbAtCut = limbBones->world;
			for (auto& info : item.shapes) {
				std::vector<RE::NiPoint3> pts;
				if (info.geometry->skinInstance) { auto w = WeightsOf(info.geometry); for (int v = 0; v < info.geometry->data->vertexCount; v++) pts.push_back(SkinVertex(info.geometry, v, w)); }
				atCut.push_back(pts);
			}
			// Actor::HideDismemberedLimb: the item cloned beside the limb's bones, its skins rebound by name.
			clone = CloneItem(item.model, cloneShapes);
			Attach(limbNode, clone);
			for (auto* g : cloneShapes) AttachToSkeleton(limbBones, g);
			int smpSlots = 0, toRoot = 0, total = 0;
			for (auto* g : cloneShapes)
				for (uint32_t i = 0; g->skinInstance && i < g->skinInstance->boneCount; ++i) {
					++total;
					toRoot += g->skinInstance->bones[i] == limbBones;
				}
			(void)smpSlots;
			printf("cut at %.1f s: %s; the clone's %d skin slots: %d on the limb's root (name not in the limb), %d on a limb bone of their name\n",
				frame * dt, name, total, toRoot, total - toRoot);
			if (mode == "old") {
				hdt::SkyrimSystemCreator again;
				hdt::DefaultBBP::PhysicsFile_t f2{ item.physicsFile, {} };
				cloneSystem = again.createOrUpdateSystem(sk.actor, clone, &f2, {}, nullptr);
				printf("old plugin: physics built on the clone: %s\n", cloneSystem ? "yes" : "no");
				if (cloneSystem) world->addSkinnedMeshSystem(cloneSystem.get());
			}
		}
		// The ragdoll: the body falls back over a second (the pelvis turning 80 degrees, the actor's root staying), the limb
		// flies off sideways and down, spinning.
		if (limbNode) {
			const float t = (frame - cutFrame) * dt;
			const float fall = std::min(t, 1.0f);
			pelvis->local = pelvisRest;
			pelvis->local.rotate = pelvisRest.rotate * RotX(-1.4f * fall);
			pelvis->local.translate.z = pelvisRest.translate.z - 50.0f * fall;
			limbBones->local = limbStart;
			limbBones->local.translate = limbStart.translate + RE::NiPoint3(60.0f * t, 30.0f * t, -std::min(60.0f * t * t, 70.0f));
			limbBones->local.rotate = RotZ(3.0f * t) * RotX(2.0f * t) * limbStart.rotate;
		}
		hdt::updateTransformUpDown(sk.actor);
		if (mode == "hold" && limbNode) PlaceDroppedBones(limbNode, limbNode);
		world->doUpdate(dt);
		for (auto& b : system->getBones()) {
			auto o = b->m_rig.getWorldTransform().getOrigin();
			if (!std::isfinite(o.x()) || !std::isfinite(o.y()) || !std::isfinite(o.z())) bad = true;
		}
	}

	// The limb's visible vertices: the clone's, in the limb's partitions (its body part, its section cap 100+, its torso cap 1000+).
	printf("\nthe severed limb after 2 s of ragdoll (each vertex against where it was at the cut, carried rigidly with the limb):\n");
	std::map<std::string, std::pair<int, float>> byBone;   // dominant bone -> count over 5 units, worst
	int shown = 0, over5 = 0, over30 = 0;
	float worst = 0;
	for (size_t s = 0; s < cloneShapes.size() && s < bodyPart.size(); s++) {
		auto* g = cloneShapes[s];
		if (!g->skinInstance) continue;
		auto weights = WeightsOf(g);
		const RE::NiTransform carry = limbBones->world * limbAtCut.Invert();
		int shapeShown = 0, shapeOver = 0;
		float shapeWorst = 0;
		for (int v = 0; v < g->data->vertexCount; v++) {
			const int bp = v < (int)bodyPart[s].size() ? bodyPart[s][v] : -1;
			if (bp != limb && bp != 100 + limb && bp != 1000 + limb) continue;
			RE::NiPoint3 drawn = SkinVertex(g, v, weights);
			if (s >= atCut.size() || v >= (int)atCut[s].size()) continue;
			RE::NiPoint3 rigid = carry * atCut[s][v];
			const float d = (drawn - rigid).Length();
			int top = -1;
			float tw = 0;
			for (auto& [slot, w] : weights[v]) if (w > tw) { tw = w; top = slot; }
			std::string bone = top >= 0 && g->skinInstance->bones[top] ? g->skinInstance->bones[top]->m_name : "?";
			// the slot's original name: the item NIF's (the clone's slot may now hold the limb root)
			if (top >= 0 && item.shapes[s].geometry->skinInstance->bones[top] && item.shapes[s].geometry->skinInstance->bones[top]->m_name)
				bone = item.shapes[s].geometry->skinInstance->bones[top]->m_name;
			++shown; ++shapeShown;
			if (d > 5 && getenv("DISMEMBERTEST_DETAIL") && shapeOver < 12) {
				printf("    v%-5d part %d off %.1f:", v, bp, d);
				for (auto& [slot, w] : weights[v]) { auto* o = item.shapes[s].geometry->skinInstance->bones[slot]; printf(" %s %.2f", o && o->m_name ? o->m_name : "?", w); }
				printf("\n");
			}
			if (d > 5) { ++over5; ++shapeOver; auto& e = byBone[bone]; e.first++; e.second = std::max(e.second, d); }
			if (d > 30) ++over30;
			worst = std::max(worst, d);
			shapeWorst = std::max(shapeWorst, d);
		}
		if (shapeShown) printf("  %-22s %5d limb vertices, %5d off by over 5 units, worst %.1f\n", g->m_name, shapeShown, shapeOver, shapeWorst);
	}
	printf("all: %d limb vertices, %d off by over 5 units, %d over 30, worst %.1f units\n", shown, over5, over30, worst);
	for (auto& [bone, e] : byBone) printf("  weighted most to %-26s %5d vertices off, worst %.1f\n", bone.c_str(), e.first, e.second);
	if (bad) printf("NaN in the body's physics\n");
	return 0;
}
