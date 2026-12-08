// smprepair: makes an SMP NIF work again after an editor saved it (Outfit Studio removes every skin bone no vertex
// weights, with its node: the cloth's anchor rows, a rope's top link). "SMP Bones" names each skin slot's bone in slot
// order, which the plugin needs (New Vegas drops an item's own bone nodes on attach), so the saved file's list no longer
// matches its skin and the anchors the physics hangs the cloth from are gone.
//
//   smprepair edited.nif reference.nif out.nif
//   smprepair --list in.nif skeleton.nif out.nif    (writes a missing list: see listMode)
//   smprepair --all-bones in.nif out.nif           (every bone in every skin, for Blender / 3ds Max: see allBonesMode)
//
// reference.nif: the file before the edit (smpdress or smpify output). Per shape with "SMP Bones":
//   - every SMP bone of the old list missing from the skin goes back in, unweighted, its node and skin-to-bone taken
//     from the reference (bones without a parent in the list, the body's, are not needed and are left out);
//   - "SMP Bones" is written again in the skin's slot order, each bone's parent as before.
// Everything else (weights, geometry, edits) is kept.
#include "nif.h"
#include "smplist.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
using namespace nif;
namespace fs = std::filesystem;

namespace {   // internal: the previewer links this tool in (NVSMPPreviewer.exe smprepair ...)

static std::string strName(const File& f, int block)
{
	if (block < 0 || block >= (int)f.blocks.size()) return "";
	Reader r(f.blocks[block].data(), f.blocks[block].size());
	uint32_t s = r.u32();
	return s < f.strings.size() ? f.strings[s] : "";
}

static int findBlockByName(const File& f, const std::string& name, bool nodes)
{
	for (size_t i = 0; i < f.blocks.size(); i++) {
		bool node = isNodeType(f.typeOf(i));
		if (node == nodes && strName(f, (int)i) == name) return (int)i;
	}
	return -1;
}

// A string extra data's name and value.
static std::pair<std::string, std::string> stringExtra(const File& f, int block)
{
	if (f.typeOf(block) != "NiStringExtraData") return {};
	Reader r(f.blocks[block].data(), f.blocks[block].size());
	uint32_t n = r.u32(), v = r.u32();
	return { n < f.strings.size() ? f.strings[n] : "", v < f.strings.size() ? f.strings[v] : "" };
}

static bool isSmpBonesKey(const std::string& k) { return k == "SMP Bones" || k.rfind("SMP Bones ", 0) == 0; }

static void addStringExtra(File& f, AVObject& av, const std::string& name, const std::string& value)
{
	Writer w;
	w.u32(f.addString(name));
	w.u32(f.addString(value));
	av.extraData.push_back(f.addBlock("NiStringExtraData", w.b));
}

// As smpdress: pieces under 2000 characters, split between entries (Outfit Studio cannot read 2048 or more).
static void addSmpBones(File& f, AVObject& av, const std::string& list)
{
	size_t at = 0;
	for (int piece = 1; at < list.size() || piece == 1; ++piece) {
		size_t end = list.size();
		if (end - at > 2000) end = list.rfind(';', at + 2000) + 1;
		addStringExtra(f, av, piece == 1 ? "SMP Bones" : "SMP Bones " + std::to_string(piece), list.substr(at, end - at));
		at = end;
	}
}

// --list: writes "SMP Bones" on every skinned shape that has none, for an SMP item made outside these tools (a Skyrim
// body or outfit rigged with extra bones), and keeps those shapes' vertex data: smplist.h (shared with NV SMP Prepare).
static int listMode(const char* in, const char* skeletonPath, const char* out)
{
	File f;
	f.load(in);
	auto skeleton = smplist::skeletonBones(skeletonPath);
	// The physics XML the NIF names (relative to Data: the folder holding the NIF's Meshes folder), else one of that
	// name beside the NIF: its constraints say where bones sitting on the NIF's root hang.
	std::map<std::string, std::string> xmlParents;
	if (std::string physics = smplist::physicsPath(f); !physics.empty()) {
		std::vector<fs::path> tries;
		for (fs::path p = fs::absolute(in).parent_path(); p.has_parent_path() && p != p.parent_path(); p = p.parent_path())
			if (_stricmp(p.filename().string().c_str(), "meshes") == 0) { tries.push_back(p.parent_path() / physics); break; }
		tries.push_back(fs::absolute(in).parent_path() / fs::path(physics).filename());
		for (auto& t : tries) {
			std::ifstream x(t, std::ios::binary);
			if (!x) continue;
			std::stringstream text;
			text << x.rdbuf();
			xmlParents = smplist::constraintParents(text.str(), skeleton);
			printf("parents from %s (%zu bones placed by its constraints)\n", t.string().c_str(), xmlParents.size());
			break;
		}
		if (xmlParents.empty()) printf("physics file %s not found: bones on the NIF's root hang from the skeleton bone they share most weight with\n", physics.c_str());
	}
	auto done = smplist::addLists(f, skeleton, xmlParents);
	std::set<std::string> shapes;
	for (auto& d : done) {
		shapes.insert(d.shape);
		std::string own;
		for (auto& o : d.own) own += (own.empty() ? "" : ", ") + o;
		printf("%s: SMP Bones written (its own: %s)\n", d.shape.c_str(), own.c_str());
	}
	int flags = smplist::keepVertexData(f, shapes);
	if (done.empty() && !flags && std::string(in) == out) { printf("nothing to add: %s left as it was\n", in); return 0; }
	f.save(out);
	printf("wrote %s (%zu shape(s))\n", out, done.size());
	return 0;
}

// --all-bones (2026-12-08, for Blender / 3ds Max): every bone of the NIF in every skinned shape's skin. The bones are
// all shapes' skin bones and the nodes named in any "SMP Bones" list; each shape lacking one gets it, unweighted, at
// the end of its skin (the partitions' slot numbers stay right), its skin-to-bone from a shape that has it (else from
// the node's place in the NIF). A shape's "SMP Bones" list gets the new slots, each bone's parent as another list
// gives it; a shape with no list gets one if it now has bones the game's skeleton lacks (a parent somewhere).
static int allBonesMode(const char* in, const char* out)
{
	File f;
	f.load(in);
	struct Shape { int block; Geometry g; SkinInstance skin; SkinData sd; std::vector<std::string> slots; bool hasList = false; };
	std::vector<Shape> shapes;
	std::vector<std::string> order;                  // every bone, first seen first
	std::map<std::string, int> nodeOf;               // bone -> its node block
	std::map<std::string, Transform> bind;           // bone -> its place in the root's parent's space (inverse skin-to-bone, R taken out)
	std::map<std::string, std::string> parentOf;     // from the lists
	auto see = [&](const std::string& n, int node) { if (!nodeOf.count(n)) { nodeOf[n] = node; order.push_back(n); } };
	for (size_t si = 0; si < f.blocks.size(); si++) {
		const std::string& type = f.typeOf(si);
		if (type != "NiTriShape" && type != "NiTriStrips") continue;
		Shape s;
		s.block = (int)si;
		s.g.read(f.blocks[si]);
		if (s.g.skin < 0) continue;
		s.skin.read(f.blocks[s.g.skin], f.typeOf(s.g.skin) == "BSDismemberSkinInstance");
		s.sd.read(f.blocks[s.skin.data]);
		for (size_t k = 0; k < s.skin.bones.size(); k++) {
			std::string n = strName(f, s.skin.bones[k]);
			s.slots.push_back(n);
			if (s.skin.bones[k] < 0) continue;
			see(n, s.skin.bones[k]);
			// Bound: R * B * S2B = identity, so B = inverse(R) * inverse(S2B).
			if (!bind.count(n)) bind[n] = s.sd.skinTransform.inverse() * s.sd.bones[k].skinToBone.inverse();
		}
		std::string list;
		for (int e : s.g.av.extraData) if (auto [k, v] = stringExtra(f, e); isSmpBonesKey(k)) { list += v; s.hasList = true; }
		for (size_t a = 0, b; (b = list.find(';', a)) != std::string::npos; a = b + 1)
			if (size_t bar = list.find('|', a); bar < b && bar + 1 < b) parentOf[list.substr(a, bar - a)] = list.substr(bar + 1, b - bar - 1);
		shapes.push_back(std::move(s));
	}
	// Nodes a list names that no skin has (an anchor Outfit Studio left out of every skin): placed by the NIF's tree.
	std::map<int, int> parentNode;
	for (size_t i = 0; i < f.blocks.size(); i++) {
		if (!isNodeType(f.typeOf(i))) continue;
		AVObject n;
		Reader r(f.blocks[i].data(), f.blocks[i].size());
		n.read(r, true);
		for (int c : n.children) if (c >= 0) parentNode[c] = (int)i;
	}
	for (auto& [name, parent] : parentOf) {
		if (nodeOf.count(name)) continue;
		int node = findBlockByName(f, name, true);
		if (node < 0) { printf("note: %s is in a list but not in the NIF: left out\n", name.c_str()); continue; }
		see(name, node);
		Transform t;
		for (int b = node; b >= 0; b = parentNode.count(b) ? parentNode[b] : -1) {
			AVObject n;
			Reader r(f.blocks[b].data(), f.blocks[b].size());
			n.read(r, true);
			t = n.local * t;   // up to and with the root: the root's parent's space
		}
		bind[name] = t;
	}
	int changed = 0;
	for (auto& s : shapes) {
		std::set<std::string> has(s.slots.begin(), s.slots.end());
		std::vector<std::string> added;
		for (auto& n : order) {
			if (has.count(n)) continue;
			SkinData::Bone bone;
			bone.skinToBone = bind[n].inverse() * s.sd.skinTransform.inverse();   // S2B = inverse(B) * inverse(R)
			s.skin.bones.push_back(nodeOf[n]);
			s.sd.bones.push_back(bone);
			s.slots.push_back(n);
			added.push_back(n);
		}
		const std::string name = strName(f, s.block);
		if (added.empty()) { printf("%s: has every bone (%zu)\n", name.c_str(), s.slots.size()); continue; }
		bool needList = s.hasList;
		for (auto& n : added) needList |= parentOf.count(n) > 0;
		if (needList) {
			std::string fresh;
			for (auto& n : s.slots) fresh += n + "|" + (parentOf.count(n) ? parentOf[n] : "") + ";";
			std::vector<int32_t> kept;
			for (int e : s.g.av.extraData) if (!isSmpBonesKey(stringExtra(f, e).first)) kept.push_back(e);
			s.g.av.extraData = kept;   // the old pieces' blocks stay in the file, unreferenced
			addSmpBones(f, s.g.av, fresh);
			f.blocks[s.block] = s.g.write();
		}
		f.blocks[s.g.skin] = s.skin.write();
		f.blocks[s.skin.data] = s.sd.write();
		printf("%s: %zu bone(s) added, unweighted (%zu now)%s\n", name.c_str(), added.size(), s.slots.size(), needList ? ", SMP Bones written" : "");
		changed++;
	}
	if (!changed && std::string(in) == out) { printf("nothing to add: %s left as it was\n", in); return 0; }
	f.save(out);
	printf("wrote %s (%d shape(s) changed, %zu bones in all)\n", out, changed, order.size());
	return 0;
}

}

int main(int argc, char** argv)
{
	if (argc >= 5 && std::string(argv[1]) == "--list") {
		try { return listMode(argv[2], argv[3], argv[4]); }
		catch (const std::exception& e) { printf("error: %s\n", e.what()); return 1; }
	}
	if (argc >= 4 && std::string(argv[1]) == "--all-bones") {
		try { return allBonesMode(argv[2], argv[3]); }
		catch (const std::exception& e) { printf("error: %s\n", e.what()); return 1; }
	}
	if (argc < 4) { printf("usage: smprepair edited.nif reference.nif out.nif\n       smprepair --list in.nif skeleton.nif out.nif\n       smprepair --all-bones in.nif out.nif\n"); return 1; }
	try {
		File f, ref;
		f.load(argv[1]);
		ref.load(argv[2]);
		AVObject root;
		{ Reader r(f.blocks[0].data(), f.blocks[0].size()); root.read(r, true); }
		const Bytes rootTail(f.blocks[0].begin() + root.tailPos, f.blocks[0].end());
		bool rootChanged = false;
		int shapes = 0;

		for (size_t si = 0; si < f.blocks.size(); si++) {
			const std::string& type = f.typeOf(si);
			if (type != "NiTriShape" && type != "NiTriStrips") continue;
			Geometry g;
			g.read(f.blocks[si]);
			// The old list, joined from its pieces.
			std::string list;
			std::map<int, std::string> pieces;
			for (int e : g.av.extraData) {
				auto [k, v] = stringExtra(f, e);
				if (k == "SMP Bones") pieces[1] = v;
				else if (k.rfind("SMP Bones ", 0) == 0) pieces[atoi(k.c_str() + 10)] = v;
			}
			if (pieces.empty()) continue;
			for (auto& [i, v] : pieces) list += v;
			std::vector<std::pair<std::string, std::string>> old;   // name, parent, in the old slot order
			for (size_t p = 0; p < list.size();) {
				size_t end = list.find(';', p);
				std::string entry = list.substr(p, end == std::string::npos ? std::string::npos : end - p);
				size_t bar = entry.find('|');
				if (!entry.empty()) old.push_back({ entry.substr(0, bar), bar == std::string::npos ? "" : entry.substr(bar + 1) });
				if (end == std::string::npos) break;
				p = end + 1;
			}
			std::map<std::string, std::string> parentOf(old.begin(), old.end());
			const std::string shapeName = strName(f, (int)si);

			bool dism = f.typeOf(g.skin) == "BSDismemberSkinInstance";
			SkinInstance skin;
			skin.read(f.blocks[g.skin], dism);
			SkinData sd;
			sd.read(f.blocks[skin.data]);
			std::vector<std::string> slots;
			for (int b : skin.bones) slots.push_back(strName(f, b));

			// The reference shape's skin, for the missing bones' skin-to-bone.
			int refShape = findBlockByName(ref, shapeName, false);
			SkinData refSd;
			std::vector<std::string> refSlots;
			if (refShape >= 0) {
				Geometry rg;
				rg.read(ref.blocks[refShape]);
				bool rdism = ref.typeOf(rg.skin) == "BSDismemberSkinInstance";
				SkinInstance rs;
				rs.read(ref.blocks[rg.skin], rdism);
				refSd.read(ref.blocks[rs.data]);
				for (int b : rs.bones) refSlots.push_back(strName(ref, b));
			}

			int restored = 0;
			for (auto& [name, parent] : old) {
				if (parent.empty()) continue;   // a body bone: not needed
				bool present = false;
				for (auto& s : slots) present |= s == name;
				if (present) continue;
				// Its node: the edited file's if still there, else the reference's, under the root.
				int node = findBlockByName(f, name, true);
				if (node < 0) {
					int refNode = findBlockByName(ref, name, true);
					if (refNode < 0) throw std::runtime_error(name + " is in neither file");
					AVObject n;
					{ Reader r(ref.blocks[refNode].data(), ref.blocks[refNode].size()); n.read(r, true); }
					n.name = f.addString(name);
					n.extraData.clear(); n.children.clear(); n.effects.clear(); n.properties.clear();
					n.controller = -1; n.collision = -1;
					Writer w;
					n.write(w);
					node = f.addBlock("NiNode", w.b);
					root.children.push_back(node);
					rootChanged = true;
				}
				SkinData::Bone bone;
				size_t k = 0;
				for (; k < refSlots.size() && refSlots[k] != name; k++) {}
				if (k == refSlots.size()) throw std::runtime_error(name + " is not in the reference's " + shapeName + " skin");
				bone.skinToBone = refSd.bones[k].skinToBone;
				skin.bones.push_back(node);
				sd.bones.push_back(bone);
				slots.push_back(name);
				restored++;
			}

			// "SMP Bones" again, in the skin's slot order.
			std::string fresh;
			for (auto& s : slots) fresh += s + "|" + (parentOf.count(s) ? parentOf[s] : "") + ";";
			std::vector<int32_t> kept;
			for (int e : g.av.extraData) if (!isSmpBonesKey(stringExtra(f, e).first)) kept.push_back(e);
			g.av.extraData = kept;   // the old pieces' blocks stay in the file, unreferenced
			addSmpBones(f, g.av, fresh);
			f.blocks[si] = g.write();
			f.blocks[g.skin] = skin.write();
			f.blocks[skin.data] = sd.write();
			printf("%s: %zu skin bones (%d restored), SMP Bones rewritten\n", shapeName.c_str(), slots.size(), restored);
			shapes++;
		}
		if (rootChanged) {
			Writer w;
			root.write(w);
			w.raw(rootTail.data(), rootTail.size());
			f.blocks[0] = w.b;
		}
		f.save(argv[3]);
		printf("wrote %s (%d shape(s))\n", argv[3], shapes);
	}
	catch (const std::exception& e) { printf("error: %s\n", e.what()); return 1; }
	return 0;
}
