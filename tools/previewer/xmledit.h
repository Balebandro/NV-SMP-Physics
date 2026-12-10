// XML values: the numbers of an SMP physics file, editable while the previewer runs.
//
// The file's text is kept as it was read; each editable number is a slot (where it sits in that text and its value
// now). The physics is built from the text with the slots' values put in, so nothing else in the file changes (layout,
// comments, names), and saving writes that text back. Editable: the leaf numbers (<mass>0.02</mass>) and the x/y/z
// attributes (<angularLowerLimit x=".." y=".." z=".."/>) inside bone-default, bone, generic-constraint-default,
// per-vertex-shape and per-triangle-shape blocks; weight thresholds are left out (there are dozens).
//
// Chains: each <constraint-group> (a cloth column, a rope) can be made stiffer or softer, calmer or livelier, and given
// more or less side-to-side sway (smp-sway) on its own. Its constraints then get their own values written in, worked out from their template's values now:
//   <generic-constraint bodyA=".." bodyB=".." template="warp" smp-stiff="0.4" smp-lively="-0.2"><angularStiffness .../>
//   <angularLowerLimit .../><angularUpperLimit .../><angularDamping .../></generic-constraint>
// (the plugin reads a constraint's own values over its template's, as FSMP does, and ignores the smp- attributes,
// which keep the chain's slider values for the next time the file is read).
//
// Margin taper (2026-12-09 user): a cloth shape's (per-vertex-shape) margin raised from the file's pushes the chains'
// lower bones out first: the shape keeps the file's margin and each chain bone gets a <margin-multiplier> (the plugin
// skins it per vertex, so it blends across the weights). The extra margin on a bone is extra * (s^2 + (1 - s^2) t^2),
// t its place down its chain (0 at the top, 1 at the bottom), s how far the slider is toward its end (1: every chain
// bone has it all, as a plain margin). Written <margin smp-margin="M">m0</margin> and
// <margin-multiplier smp-taper="1">..</margin-multiplier> (the plugin ignores the attributes; they keep the slider).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace xmledit
{
	struct Slot
	{
		size_t at = 0, len = 0;   // in the original text
		float value = 0, original = 0;
	};

	// One editable line: a leaf number (1 slot) or an x/y/z vector (3 slots).
	struct Field
	{
		std::string label;        // the element (and its parents inside the block): "mass", "shape/halfExtend"
		std::vector<int> slots;
	};

	struct Block
	{
		std::string label;        // "bone-default cloth", "per-vertex-shape Upperbody:TornCho"
		std::vector<Field> fields;
	};

	// A constraint of a chain: where its element sits in the original text.
	struct Link
	{
		size_t start = 0, end = 0;   // the whole element, "<generic-constraint" .. "/>" or "</generic-constraint>"
		std::string bodyA, bodyB, tmpl;
		// Removed: the constraint is left out (written as a comment) and bodyA made an animated bone (<mass>0</mass> in
		// its <bone> element: it follows its parent as modelled, as the anchors do).
		bool removed = false;
		size_t boneAt = std::string::npos;   // bodyA's <bone> element: where it starts, and where its start tag ends
		size_t boneTagEnd = 0;
		// This constraint's own soft-stiff (-1 .. 2; past 1 its swing narrows, to nothing at 2: locked, it holds its pose
		// on its parent) and calm-lively (-1 .. 1); 0: the template's values. Written as smp-stiff / smp-lively.
		float stiff = 0, lively = 0, origStiff = 0, origLively = 0;
		// Its side-to-side swing (-1 .. 1): the y angular limit (the SMP bones keep the body's axes: x right, y forward,
		// z up, so swinging about y is to the sides). -1: none, 0: the template's, 1: 2.5 times as wide (at most 1.5,
		// near the joint's limit on y). Written as smp-sway.
		float sway = 0, origSway = 0;
	};

	struct Chain
	{
		std::string label;           // the bones' common name: "SMP Cape0 C06"
		std::vector<Link> links;
		float stiff = 0, lively = 0, origStiff = 0, origLively = 0;   // the chain sliders (they set every link's): as its first link's
		float sway = 0, origSway = 0;
	};

	// A collision shape's tags (a per-vertex-shape or per-triangle-shape): what it is (<tag>), what it ignores
	// (<no-collide-with-tag>) and, when set, the only tags it collides with (<can-collide-with-tag>). Edited, its tag
	// lines are written afresh after its start tag; nothing else in it changes.
	struct TagShape
	{
		std::string kind, name;                    // "per-vertex-shape", "SMP Proxy:Tooth"
		enum { kTags, kIgnores, kOnly, kLists };
		std::vector<std::string> lists[kLists], original[kLists];
		size_t insertAt = 0;                       // where its tag lines are written: where the first was, else after its start tag
		std::vector<std::pair<size_t, size_t>> lines;   // its tag lines in the text (each whole line), removed when edited
		std::string indent = "\t\t";

		bool Edited() const { for (int k = 0; k < kLists; k++) if (lists[k] != original[k]) return true; return false; }

		// The plugin's rule (SkinnedMeshBody::canCollideWith): with "only" tags, it collides with a shape carrying one
		// of them; else with any shape carrying none of its ignored tags. Two shapes collide when both allow it (and
		// not both are animated, which the file does not say).
		bool Allows(const std::vector<std::string>& otherTags) const
		{
			auto has = [](const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); };
			if (!lists[kOnly].empty()) { for (auto& t : otherTags) if (has(lists[kOnly], t)) return true; return false; }
			for (auto& t : otherTags) if (has(lists[kIgnores], t)) return false;
			return true;
		}
		bool CollidesWith(const TagShape& o) const { return Allows(o.lists[kTags]) && o.Allows(lists[kTags]); }
	};

	// A bone's impact sounds (a <bone name=".."> element): its files (<impact-sound>, <impact-sound-hard>) and three numbers
	// (<impact-speed>, <impact-hard-speed>, <impact-volume>; one not in the file is the plugin's default, and written only
	// once changed). Edited, its impact lines are written afresh where the first was, else before its end tag (a bone
	// written <bone .../> or on one line is opened up for them); nothing else in it changes. A bone whose impact elements
	// share a line with something else is left to edit by hand (editable false).
	struct SoundBone
	{
		enum { kSpeed, kHardSpeed, kVolume, kValues };
		std::string name;
		std::vector<std::string> files[2], originalFiles[2];   // light, hard
		float values[kValues] = { 20, 150, 1 }, originalValues[kValues] = { 20, 150, 1 };
		bool set[kValues] = {}, originalSet[kValues] = {};     // the number is (to be) in the file
		bool editable = true;
		bool selfClosing = false, inlineEnd = false;   // written <bone .../>; its end tag on the same line as something else
		size_t tagEnd = 0, endAt = 0;                  // its start tag's '>', its "</bone>"
		size_t insertAt = 0;
		std::vector<std::pair<size_t, size_t>> lines;  // its impact lines (each whole line), removed when edited
		std::string indent = "\t\t", boneIndent = "\t";
		std::string nl = "\n";                         // the line break its start tag's line ends with (files mix them)

		bool Edited() const
		{
			for (int k = 0; k < 2; k++) if (files[k] != originalFiles[k]) return true;
			for (int k = 0; k < kValues; k++) if (set[k] != originalSet[k] || (set[k] && values[k] != originalValues[k])) return true;
			return false;
		}
		bool HasSounds() const { return !files[0].empty() || !files[1].empty(); }
	};

	// Which bones a shape's vertices are weighted to (lower-case names); unset, or a shape it does not know: every bone.
	inline std::function<bool(const std::string& shape, const std::string& bone)> gShapeHasBone;

	// A cloth shape's margin (see Margin taper above).
	struct Taper
	{
		std::string shape;
		int slot = -1;                    // the margin's slot: its value is the slider's (smp-margin when the file has it)
		float fileMargin = 0;             // the number in the element (the margin the shape keeps)
		size_t start = 0, end = 0;        // the whole <margin ..>..</margin> element
	};

	struct Doc
	{
		std::string text;         // the file as read
		std::vector<Slot> slots;
		std::vector<Block> blocks;
		std::vector<Chain> chains;
		std::vector<TagShape> shapes;
		std::vector<SoundBone> sounds;
		std::vector<Taper> tapers;
		std::vector<std::pair<size_t, size_t>> taperMultipliers;   // the smp-taper <margin-multiplier> elements in the text
		std::map<std::string, std::pair<size_t, size_t>> boneTags; // <bone> elements by name: where each starts, its start tag's '>'
		int version = 0;          // counts the files parsed (the master sliders start again at the middle for each)

		bool Edited() const
		{
			for (auto& s : slots) if (s.value != s.original) return true;
			for (auto& c : chains) {
				for (auto& l : c.links) if (l.removed || l.stiff != l.origStiff || l.lively != l.origLively || l.sway != l.origSway) return true;
			}
			for (auto& s : shapes) if (s.Edited()) return true;
			for (auto& s : sounds) if (s.Edited()) return true;
			return false;
		}

		void Reset()
		{
			for (auto& s : slots) s.value = s.original;
			for (auto& c : chains) {
				c.stiff = c.origStiff; c.lively = c.origLively; c.sway = c.origSway;
				for (auto& l : c.links) { l.removed = false; l.stiff = l.origStiff; l.lively = l.origLively; l.sway = l.origSway; }
			}
			for (auto& s : shapes) for (int k = 0; k < TagShape::kLists; k++) s.lists[k] = s.original[k];
			for (auto& s : sounds) {
				for (int k = 0; k < 2; k++) s.files[k] = s.originalFiles[k];
				for (int k = 0; k < SoundBone::kValues; k++) { s.values[k] = s.originalValues[k]; s.set[k] = s.originalSet[k]; }
			}
		}

		static constexpr const char* kSoundFiles[2] = { "impact-sound", "impact-sound-hard" };
		static constexpr const char* kSoundValues[SoundBone::kValues] = { "impact-speed", "impact-hard-speed", "impact-volume" };

		void ParseSounds()
		{
			sounds.clear();
			auto lineStart = [&](size_t p) { while (p > 0 && text[p - 1] != '\n') p--; return p; };
			auto lineEnd = [&](size_t p) { size_t e = text.find('\n', p); return e == std::string::npos ? text.size() : e + 1; };
			auto blank = [&](size_t a, size_t e) { for (size_t p = a; p < e; p++) if (!isspace((unsigned char)text[p])) return false; return true; };
			std::vector<std::pair<size_t, size_t>> comments;
			for (size_t c = 0; (c = text.find("<!--", c)) != std::string::npos;) {
				size_t e = text.find("-->", c);
				e = e == std::string::npos ? text.size() : e + 3;
				comments.push_back({ c, e });
				c = e;
			}
			auto inComment = [&](size_t p) { for (auto& [a, e] : comments) if (p >= a && p < e) return true; return false; };
			for (size_t i = 0; (i = text.find("<bone ", i)) != std::string::npos;) {
				const size_t tagEnd = text.find('>', i);
				if (tagEnd == std::string::npos) break;
				if (inComment(i)) { i = tagEnd; continue; }
				SoundBone s;
				const size_t n = text.find("name=\"", i);
				if (n == std::string::npos || n > tagEnd) { i = tagEnd; continue; }
				s.name = text.substr(n + 6, text.find('"', n + 6) - (n + 6));
				s.tagEnd = tagEnd;
				const size_t ls = lineStart(i);
				s.boneIndent = blank(ls, i) ? text.substr(ls, i - ls) : "\t";
				s.indent = s.boneIndent + "\t";
				s.selfClosing = text[tagEnd - 1] == '/';
				{ const size_t le = lineEnd(tagEnd); s.nl = le >= 2 && text[le - 1] == '\n' && text[le - 2] == '\r' ? "\r\n" : "\n"; }
				if (!s.selfClosing) {
					s.endAt = text.find("</bone>", tagEnd);
					if (s.endAt == std::string::npos) break;
					s.inlineEnd = !blank(lineStart(s.endAt), s.endAt);
					s.insertAt = s.inlineEnd ? s.endAt : lineStart(s.endAt);
					// Its children's indent, from the first one on a line of its own.
					for (size_t c = text.find('<', tagEnd); c != std::string::npos && c < s.endAt; c = text.find('<', c + 1))
						if (blank(lineStart(c), c) && lineStart(c) > tagEnd) { s.indent = text.substr(lineStart(c), c - lineStart(c)); break; }
					for (size_t c = text.find("<impact-", tagEnd); c != std::string::npos && c < s.endAt; c = text.find("<impact-", c + 1)) {
						if (inComment(c)) continue;
						const size_t ne = text.find('>', c);
						if (ne == std::string::npos) break;
						const std::string name = text.substr(c + 1, ne - c - 1);
						const size_t close = text.find("</" + name + ">", ne);
						if (close == std::string::npos || close > s.endAt) { s.editable = false; break; }
						std::string v = text.substr(ne + 1, close - ne - 1);
						while (!v.empty() && isspace((unsigned char)v.back())) v.pop_back();
						while (!v.empty() && isspace((unsigned char)v.front())) v.erase(v.begin());
						const size_t a = lineStart(c), e = lineEnd(close);
						// Alone on its line, or the bone is left to edit by hand.
						if (!blank(a, c) || !blank(close + name.size() + 3, e)) s.editable = false;
						bool known = false;
						for (int k = 0; k < 2; k++) if (name == kSoundFiles[k]) { s.files[k].push_back(v); known = true; }
						for (int k = 0; k < SoundBone::kValues; k++)
							if (name == kSoundValues[k]) { s.values[k] = (float)atof(v.c_str()); s.set[k] = true; known = true; }
						if (!known) continue;   // another impact- element: not ours, left alone
						if (s.lines.empty()) { s.insertAt = a; s.indent = text.substr(a, c - a); }
						s.lines.push_back({ a, e });
						c = close;
					}
				}
				for (int k = 0; k < 2; k++) s.originalFiles[k] = s.files[k];
				for (int k = 0; k < SoundBone::kValues; k++) { s.originalValues[k] = s.values[k]; s.originalSet[k] = s.set[k]; }
				sounds.push_back(s);
				i = tagEnd;
			}
		}

		// An edited bone's impact lines, as written (each ending with the bone's own line break).
		std::string SoundLines(const SoundBone& s) const
		{
			const std::string& nl = s.nl;
			std::string out;
			for (int k = 0; k < 2; k++)
				for (auto& f : s.files[k]) out += s.indent + "<" + kSoundFiles[k] + ">" + f + "</" + kSoundFiles[k] + ">" + nl;
			for (int k = 0; k < SoundBone::kValues; k++) {
				if (!s.set[k]) continue;
				char b[32];
				snprintf(b, sizeof b, "%g", s.values[k]);
				out += s.indent + "<" + kSoundValues[k] + ">" + b + "</" + kSoundValues[k] + ">" + nl;
			}
			return out;
		}

		static constexpr const char* kTagElements[TagShape::kLists] = { "tag", "no-collide-with-tag", "can-collide-with-tag" };

		void ParseShapes()
		{
			shapes.clear();
			auto lineStart = [&](size_t p) { while (p > 0 && text[p - 1] != '\n') p--; return p; };
			auto lineEnd = [&](size_t p) { size_t e = text.find('\n', p); return e == std::string::npos ? text.size() : e + 1; };
			for (const char* kind : { "per-vertex-shape", "per-triangle-shape" }) {
				const std::string open = std::string("<") + kind + " ", close = std::string("</") + kind + ">";
				for (size_t i = 0; (i = text.find(open, i)) != std::string::npos;) {
					const size_t tagEnd = text.find('>', i), end = text.find(close, i);
					if (tagEnd == std::string::npos || end == std::string::npos) break;
					const size_t c = text.rfind("<!--", i);   // inside a comment: skipped
					if (c != std::string::npos && text.find("-->", c) > i) { i = end; continue; }
					TagShape s;
					s.kind = kind;
					const size_t n = text.find("name=\"", i);
					if (n != std::string::npos && n < tagEnd) s.name = text.substr(n + 6, text.find('"', n + 6) - (n + 6));
					s.insertAt = lineEnd(tagEnd);
					for (int k = 0; k < TagShape::kLists; k++) {
						const std::string a = std::string("<") + kTagElements[k] + ">", b = std::string("</") + kTagElements[k] + ">";
						for (size_t p = tagEnd; (p = text.find(a, p)) != std::string::npos && p < end;) {
							const size_t q = text.find(b, p);
							if (q == std::string::npos || q > end) break;
							std::string v = text.substr(p + a.size(), q - p - a.size());
							while (!v.empty() && isspace((unsigned char)v.back())) v.pop_back();
							while (!v.empty() && isspace((unsigned char)v.front())) v.erase(v.begin());
							s.lists[k].push_back(v);
							const size_t ls = lineStart(p);
							if (s.lines.empty()) s.indent = text.substr(ls, p - ls);
							s.lines.push_back({ ls, lineEnd(q) });
							p = q;
						}
						s.original[k] = s.lists[k];
					}
					if (s.lines.empty()) {   // no tag lines yet: one level in from the start tag
						const size_t ls = lineStart(i);
						s.indent = text.substr(ls, i - ls) + "\t";
					}
					std::sort(s.lines.begin(), s.lines.end());
					if (!s.lines.empty()) s.insertAt = s.lines.front().first;   // where its tags were
					else {   // before its weight thresholds, if any
						const size_t w = text.find("<weight-threshold", tagEnd);
						if (w != std::string::npos && w < end) s.insertAt = lineStart(w);
					}
					shapes.push_back(s);
					i = end;
				}
			}
		}

		// An edited shape's tag lines, as written.
		std::string TagLines(const TagShape& s) const
		{
			const std::string nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
			std::string out;
			for (int k = 0; k < TagShape::kLists; k++)
				for (auto& v : s.lists[k]) out += s.indent + "<" + kTagElements[k] + ">" + v + "</" + kTagElements[k] + ">" + nl;
			return out;
		}

		// A template's x/y/z field as it is now ("generic-constraint-default warp", "angularStiffness").
		bool TemplateValue(const std::string& tmpl, const char* field, float v[3]) const
		{
			for (auto& b : blocks) {
				if (b.label != "generic-constraint-default " + tmpl) continue;
				for (auto& f : b.fields)
					if (f.label == field && f.slots.size() == 3) { for (int k = 0; k < 3; k++) v[k] = slots[f.slots[k]].value; return true; }
			}
			return false;
		}

		// A chain constraint's element with its own values: its template's, scaled as the master sliders scale them.
		std::string LinkElement(const Link& l) const
		{
			std::string head = "<generic-constraint bodyA=\"" + l.bodyA + "\" bodyB=\"" + l.bodyB + "\" template=\"" + l.tmpl + "\"";
			if (l.stiff == 0 && l.lively == 0 && l.sway == 0) return head + "/>";
			char b[512];
			snprintf(b, sizeof b, " smp-stiff=\"%g\" smp-lively=\"%g\"", l.stiff, l.lively);
			std::string out = head + b;
			if (l.sway != 0) {
				snprintf(b, sizeof b, " smp-sway=\"%g\"", l.sway);
				out += b;
			}
			out += ">";
			const float s = std::min(l.stiff, 1.0f), lock = l.stiff > 1 ? std::max(0.0f, 2.0f - l.stiff) : 1.0f;   // past 1: the swing narrows to none
			float k[3], lo[3], hi[3], d[3];
			if (TemplateValue(l.tmpl, "angularStiffness", k)) {
				for (float& x : k) x = x > 0 ? x * std::pow(10.0f, s) : (s > 0 ? 2.0f * s : 0.0f);
				snprintf(b, sizeof b, "<angularStiffness x=\"%g\" y=\"%g\" z=\"%g\"/>", k[0], k[1], k[2]);
				out += b;
			}
			if (TemplateValue(l.tmpl, "angularLowerLimit", lo) && TemplateValue(l.tmpl, "angularUpperLimit", hi)) {
				for (int i = 0; i < 3; i++)
					for (float* x : { &lo[i], &hi[i] }) {
						float a = i < 2 ? std::min(std::fabs(*x) * std::pow(2.5f, -s), std::max(1.5f, std::fabs(*x))) : std::fabs(*x);   // the twist (z) only narrows when locking
						if (i == 1 && l.sway != 0)   // side to side
							a = l.sway < 0 ? a * (1 + l.sway) : std::min(a * std::pow(2.5f, l.sway), std::max(1.5f, a));
						a *= lock;
						*x = *x < 0 ? -a : a;
					}
				snprintf(b, sizeof b, "<angularLowerLimit x=\"%g\" y=\"%g\" z=\"%g\"/><angularUpperLimit x=\"%g\" y=\"%g\" z=\"%g\"/>", lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
				out += b;
			}
			if (TemplateValue(l.tmpl, "angularDamping", d)) {
				for (float& x : d) x = x > 0 ? x * std::pow(10.0f, -l.lively) : (l.lively < 0 ? -0.5f * l.lively : 0.0f);
				snprintf(b, sizeof b, "<angularDamping x=\"%g\" y=\"%g\" z=\"%g\"/>", d[0], d[1], d[2]);
				out += b;
			}
			return out + "</generic-constraint>";
		}

		// The text with the slots' values and the chains' constraints in.
		std::string Compose() const
		{
			struct Edit { size_t at, len; std::string with; };
			std::vector<Edit> edits;
			for (size_t k = 0; k < slots.size(); k++) {
				auto& s = slots[k];
				if (s.value == s.original) continue;
				bool taper = false;   // written whole below
				for (auto& t : tapers) taper |= t.slot == (int)k;
				if (taper) continue;
				char b[32];
				snprintf(b, sizeof b, "%g", s.value);
				edits.push_back({ s.at, s.len, b });
			}
			// Children added to <bone> elements (by their start tag's '>'): a removed constraint's mass, the margin taper.
			std::map<size_t, std::string> boneExtra;
			// The margin taper: when any cloth margin changed, every taper is written afresh (see the top of the file).
			bool taperEdited = false;
			for (auto& t : tapers) taperEdited |= slots[t.slot].value != slots[t.slot].original;
			if (taperEdited) {
				for (auto& [a, e] : taperMultipliers) edits.push_back({ a, e - a, "" });
				std::map<std::string, float> ratio;   // bone -> margin multiplier
				for (auto& t : tapers) {
					const float m = slots[t.slot].value, m0 = t.fileMargin;
					const bool taper = m > m0 && m0 > 0;
					char b[96];
					if (taper) snprintf(b, sizeof b, "<margin smp-margin=\"%g\">%g</margin>", m, m0);
					else snprintf(b, sizeof b, "<margin>%g</margin>", m);
					edits.push_back({ t.start, t.end - t.start, b });
					if (!taper) continue;
					const float hi = m0 > 5 ? m0 * 2 : 5;   // the slider's end (Range)
					const float s = std::clamp((m - m0) / std::max(hi - m0, 1e-3f), 0.0f, 1.0f), s2 = s * s;
					for (auto& c : chains) {
						// Each bone's place down its chain: a top (a bodyB hanging from nothing) 0, each bodyA one below its bodyB.
						std::map<std::string, int> depth;
						for (auto& l : c.links) depth.emplace(l.bodyB, 0);
						for (auto& l : c.links) depth.erase(l.bodyA);
						for (size_t pass = 0; pass < c.links.size(); pass++)
							for (auto& l : c.links) {
								auto p = depth.find(l.bodyB);
								if (p != depth.end() && !depth.count(l.bodyA)) depth[l.bodyA] = p->second + 1;
							}
						int deepest = 0;
						for (auto& [n, d] : depth) deepest = std::max(deepest, d);
						if (!deepest) continue;
						for (auto& [n, d] : depth) {
							if (gShapeHasBone && !gShapeHasBone(t.shape, n)) continue;
							const float u = (float)d / deepest, g = s2 + (1 - s2) * u * u;
							float& r = ratio[n];
							r = std::max(r, (m0 + (m - m0) * g) / m0);
						}
					}
				}
				for (auto& [n, r] : ratio) {
					auto it = boneTags.find(n);
					if (it == boneTags.end() || r <= 1.0001f) continue;
					char b[96];
					snprintf(b, sizeof b, "<margin-multiplier smp-taper=\"1\">%.4g</margin-multiplier>", r);
					boneExtra[it->second.second] += b;
				}
			}
			// A chain is written afresh whenever it or its templates changed (its values follow the templates').
			for (auto& c : chains) {
				bool templates = false;
				for (auto& l : c.links)
					for (auto& bl : blocks)
						if (bl.label == "generic-constraint-default " + l.tmpl)
							for (auto& f : bl.fields) for (int s : f.slots) templates |= slots[s].value != slots[s].original;
				for (auto& l : c.links) {
					bool rewrite = l.stiff != l.origStiff || l.lively != l.origLively || l.sway != l.origSway ||
						(templates && (l.stiff != 0 || l.lively != 0 || l.sway != 0));
					if (l.removed) {
						// The constraint as a comment ("--" cannot appear in one), and its bone animated.
						std::string was = text.substr(l.start, l.end - l.start);
						for (size_t p; (p = was.find("--")) != std::string::npos;) was.replace(p, 2, "- -");
						edits.push_back({ l.start, l.end - l.start, "<!-- removed in the previewer: " + was + " -->" });
						if (l.boneAt != std::string::npos) boneExtra[l.boneTagEnd] += "<mass>0</mass>";
					} else if (rewrite)
						edits.push_back({ l.start, l.end - l.start, LinkElement(l) });
				}
			}
			// An edited shape's tag lines: the old ones removed, the new ones written after its start tag.
			for (auto& s : shapes) {
				if (!s.Edited()) continue;
				edits.push_back({ s.insertAt, 0, TagLines(s) });
				for (auto& [a, e] : s.lines) edits.push_back({ a, e - a, "" });
			}
			// An edited bone's impact lines: the old ones removed, the new ones written where the first was (or before its end
			// tag; a bone written <bone .../> or ending on a line with something else is opened up for them).
			for (auto& s : sounds) {
				if (!s.Edited() || !s.editable) continue;
				const std::string& nl = s.nl;
				const std::string lines = SoundLines(s);
				for (auto& [a, e] : s.lines) edits.push_back({ a, e - a, "" });
				if (lines.empty()) continue;
				if (s.selfClosing) {
					std::string extra;   // this bone's added children go in the same edit
					auto x = boneExtra.find(s.tagEnd);
					if (x != boneExtra.end()) { extra = x->second; boneExtra.erase(x); }
					edits.push_back({ s.tagEnd - 1, 2, ">" + extra + nl + lines + s.boneIndent + "</bone>" });
				}
				else if (!s.lines.empty() || !s.inlineEnd) edits.push_back({ s.insertAt, 0, lines });
				else edits.push_back({ s.endAt, 0, nl + lines + s.boneIndent });
			}
			for (auto& [tagEnd, extra] : boneExtra) {
				if (text[tagEnd - 1] == '/') edits.push_back({ tagEnd - 1, 2, ">" + extra + "</bone>" });
				else edits.push_back({ tagEnd + 1, 0, extra });
			}
			// By place; an insertion before a removal at the same place.
			std::sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return a.at != b.at ? a.at < b.at : a.len < b.len; });
			std::string out;
			out.reserve(text.size() + 64);
			size_t pos = 0;
			for (auto& e : edits) {
				if (e.at < pos) continue;   // overlapping (cannot happen: slots are not inside chain constraints)
				out.append(text, pos, e.at - pos);
				out += e.with;
				pos = e.at + e.len;
			}
			out.append(text, pos, std::string::npos);
			return out;
		}

		void ParseChains()
		{
			chains.clear();
			auto attr = [&](size_t a, size_t e, const char* name) {
				std::string key = std::string(" ") + name + "=\"";
				size_t p = text.find(key, a);
				if (p == std::string::npos || p > e) return std::string();
				p += key.size();
				size_t q = text.find('"', p);
				return q == std::string::npos || q > e ? std::string() : text.substr(p, q - p);
			};
			// Comments are skipped (a removed constraint is kept in one).
			std::vector<std::pair<size_t, size_t>> comments;
			for (size_t c = 0; (c = text.find("<!--", c)) != std::string::npos;) {
				size_t e = text.find("-->", c);
				e = e == std::string::npos ? text.size() : e + 3;
				comments.push_back({ c, e });
				c = e;
			}
			auto inComment = [&](size_t p) { for (auto& [a, e] : comments) if (p >= a && p < e) return true; return false; };
			// The <bone> elements by name: where each starts and where its start tag ends.
			std::map<std::string, std::pair<size_t, size_t>> bones;
			for (size_t b = 0; (b = text.find("<bone ", b)) != std::string::npos;) {
				size_t e = text.find('>', b);
				if (e == std::string::npos) break;
				std::string n = attr(b, e, "name");
				if (!n.empty() && !inComment(b)) bones.emplace(n, std::make_pair(b, e));
				b = e;
			}
			boneTags = bones;
			size_t g = 0;
			while ((g = text.find("<constraint-group>", g)) != std::string::npos) {
				size_t ge = text.find("</constraint-group>", g);
				if (ge == std::string::npos) break;
				Chain c;
				size_t i = g;
				while ((i = text.find("<generic-constraint ", i)) != std::string::npos && i < ge) {
					size_t tagEnd = text.find('>', i);
					if (tagEnd == std::string::npos) break;
					if (inComment(i)) { i = tagEnd; continue; }
					Link l;
					l.start = i;
					l.bodyA = attr(i, tagEnd, "bodyA");
					l.bodyB = attr(i, tagEnd, "bodyB");
					l.tmpl = attr(i, tagEnd, "template");
					if (text[tagEnd - 1] == '/') l.end = tagEnd + 1;
					else {
						size_t close = text.find("</generic-constraint>", tagEnd);
						if (close == std::string::npos || close > ge) break;
						l.end = close + strlen("</generic-constraint>");
					}
					std::string s = attr(i, tagEnd, "smp-stiff"), v = attr(i, tagEnd, "smp-lively"), w = attr(i, tagEnd, "smp-sway");
					if (!s.empty()) l.stiff = l.origStiff = (float)atof(s.c_str());
					if (!v.empty()) l.lively = l.origLively = (float)atof(v.c_str());
					if (!w.empty()) l.sway = l.origSway = (float)atof(w.c_str());
					auto bone = bones.find(l.bodyA);
					if (bone != bones.end()) { l.boneAt = bone->second.first; l.boneTagEnd = bone->second.second; }
					if (!l.tmpl.empty()) c.links.push_back(l);
					i = l.end;
				}
				g = ge + 1;
				if (c.links.empty()) continue;
				c.stiff = c.origStiff = c.links[0].origStiff;
				c.lively = c.origLively = c.links[0].origLively;
				c.sway = c.origSway = c.links[0].origSway;
				// The label: what the bodies' names share, up to a space ("SMP Cape0 C06 R1", "... R2" -> "SMP Cape0 C06").
				std::string p = c.links[0].bodyA;
				for (auto& l : c.links) {
					size_t n = 0;
					while (n < p.size() && n < l.bodyA.size() && p[n] == l.bodyA[n]) n++;
					p.resize(n);
				}
				while (!p.empty() && p.back() != ' ') p.pop_back();
				while (!p.empty() && p.back() == ' ') p.pop_back();
				c.label = p.empty() ? c.links[0].bodyA : p;
				if (c.links[0].tmpl.size()) c.label += "  (" + c.links.back().tmpl + ")";
				chains.push_back(c);
			}
		}

		void Parse(const std::string& t)
		{
			text = t;
			static int parsed = 0;
			version = ++parsed;
			slots.clear();
			blocks.clear();
			tapers.clear();
			taperMultipliers.clear();
			static const char* kBlocks[] = { "bone-default", "bone", "generic-constraint-default", "per-vertex-shape", "per-triangle-shape" };
			auto isBlock = [](const std::string& n) { for (auto* b : kBlocks) if (n == b) return true; return false; };
			auto isNumber = [](const std::string& s, size_t a, size_t e) {
				if (a >= e) return false;
				char* end = nullptr;
				std::string sub = s.substr(a, e - a);
				strtod(sub.c_str(), &end);
				return end && *end == 0;
			};
			auto attr = [&](size_t tagStart, size_t tagEnd, const char* name, size_t& at, size_t& len) {
				std::string key = std::string(" ") + name + "=\"";
				size_t p = text.find(key, tagStart);
				if (p == std::string::npos || p > tagEnd) return false;
				at = p + key.size();
				size_t q = text.find('"', at);
				if (q == std::string::npos || q > tagEnd) return false;
				len = q - at;
				return true;
			};

			std::vector<std::string> stack;   // open elements
			int blockDepth = -1;              // the stack depth of the open block, -1: none
			size_t i = 0;
			while ((i = text.find('<', i)) != std::string::npos) {
				if (text.compare(i, 4, "<!--") == 0) { size_t e = text.find("-->", i); i = e == std::string::npos ? text.size() : e + 3; continue; }
				if (text.compare(i, 2, "<?") == 0) { size_t e = text.find("?>", i); i = e == std::string::npos ? text.size() : e + 2; continue; }
				size_t end = text.find('>', i);
				if (end == std::string::npos) break;
				if (text[i + 1] == '/') {   // closing tag
					if (!stack.empty()) stack.pop_back();
					if (blockDepth >= 0 && (int)stack.size() <= blockDepth) blockDepth = -1;
					i = end + 1;
					continue;
				}
				bool selfClosing = text[end - 1] == '/';
				size_t ne = i + 1;
				while (ne < end && !isspace((unsigned char)text[ne]) && text[ne] != '/' && text[ne] != '>') ne++;
				std::string name = text.substr(i + 1, ne - i - 1);

				if (blockDepth < 0 && isBlock(name) && !selfClosing) {
					Block b;
					size_t at, len;
					if (attr(i, end, "name", at, len)) b.label = name + " " + text.substr(at, len);
					else if (attr(i, end, "bodyA", at, len)) {
						b.label = name + " " + text.substr(at, len);
						size_t at2, len2;
						if (attr(i, end, "bodyB", at2, len2)) b.label += " - " + text.substr(at2, len2);
					} else b.label = name;
					blocks.push_back(b);
					blockDepth = (int)stack.size();
					stack.push_back(name);
					i = end + 1;
					continue;
				}

				// The margin taper's own multipliers: not values to edit (the shape's margin slider writes them afresh).
				size_t tat, tlen;
				if (name == "margin-multiplier" && !selfClosing && attr(i, end, "smp-taper", tat, tlen)) {
					const size_t close = text.find("</margin-multiplier>", end);
					if (close != std::string::npos) {
						taperMultipliers.push_back({ i, close + strlen("</margin-multiplier>") });
						i = close + strlen("</margin-multiplier>");
						continue;
					}
				}

				// (Impact sounds' numbers are the Impact sounds section's: see SoundBone.)
				if (blockDepth >= 0 && name != "weight-threshold" && name.rfind("impact-", 0) != 0) {
					std::string label;
					for (size_t k = blockDepth + 1; k < stack.size(); k++) label += stack[k] + "/";
					label += name;
					// x/y/z attributes
					Field f;
					f.label = label;
					for (const char* a : { "x", "y", "z" }) {
						size_t at, len;
						if (attr(i, end, a, at, len) && isNumber(text, at, at + len)) {
							Slot s; s.at = at; s.len = len; s.value = s.original = (float)atof(text.substr(at, len).c_str());
							f.slots.push_back((int)slots.size());
							slots.push_back(s);
						}
					}
					// a leaf number
					if (!selfClosing) {
						size_t close = text.find('<', end + 1);
						if (close != std::string::npos && text.compare(close, 2 + name.size(), "</" + name) == 0) {
							size_t a = end + 1, e = close;
							while (a < e && isspace((unsigned char)text[a])) a++;
							while (e > a && isspace((unsigned char)text[e - 1])) e--;
							if (isNumber(text, a, e)) {
								Slot s; s.at = a; s.len = e - a; s.value = s.original = (float)atof(text.substr(a, e - a).c_str());
								f.slots.push_back((int)slots.size());
								slots.push_back(s);
							}
						}
					}
					if (!f.slots.empty()) blocks.back().fields.push_back(f);
					// A cloth shape's margin (its own, not a nested shape's): tapered down its chains when raised.
					const std::string kVertexShape = "per-vertex-shape ";
					if (label == "margin" && f.slots.size() == 1 && blocks.back().label.compare(0, kVertexShape.size(), kVertexShape) == 0) {
						Taper t;
						t.shape = blocks.back().label.substr(kVertexShape.size());
						t.slot = f.slots[0];
						t.fileMargin = slots[t.slot].value;
						t.start = i;
						t.end = text.find("</margin>", end) + strlen("</margin>");
						size_t at, len;
						if (attr(i, end, "smp-margin", at, len)) slots[t.slot].value = slots[t.slot].original = (float)atof(text.substr(at, len).c_str());
						tapers.push_back(t);
					}
				}
				if (!selfClosing) stack.push_back(name);
				i = end + 1;
			}
			// Blocks with nothing to edit (bones that only name a template) are dropped.
			std::vector<Block> kept;
			for (auto& b : blocks) if (!b.fields.empty()) kept.push_back(b);
			blocks.swap(kept);
			ParseChains();
			ParseShapes();
			ParseSounds();
		}
	};

	// A slider range for a field, from its name.
	inline void Range(const std::string& label, float value, float& lo, float& hi)
	{
		auto has = [&](const char* s) { return label.find(s) != std::string::npos; };
		if (has("angularLowerLimit") || has("angularUpperLimit")) { lo = -3.1416f; hi = 3.1416f; }
		else if (has("LowerLimit") || has("UpperLimit")) { lo = -10; hi = 10; }
		else if (has("Damping") || has("friction") || has("restitution") || has("gravity-factor")) { lo = 0; hi = 1; }
		else if (has("mass")) { lo = 0; hi = 1; }
		else if (has("Stiffness")) { lo = 0; hi = 20; }
		else if (has("margin") || has("penetration")) { lo = 0; hi = 5; }
		else if (has("wind-factor")) { lo = 0; hi = 3; }
		else if (has("halfExtend")) { lo = 0; hi = 20; }
		else if (has("origin")) { lo = -20; hi = 20; }
		else { lo = 0; hi = 10; }
		if (value < lo) lo = value * 2;
		if (value > hi) hi = value * 2;
	}
}

namespace xmledit
{
	// The master sliders: stiff -1 (soft, relaxed) .. +1 (stiff), heavy -1 (flowy) .. +1 (heavy); 0 is the file.
	// They set, from the file's values, the cloth templates' joints and damping:
	//   stiff: the joint springs back to the modelled shape (angularStiffness, x10 at +1, /10 at -1) and how far the
	//          joints swing (angular limits x and y, /2.5 at +1, x2.5 at -1, never past 1.5 rad: wider lets it fold
	//          into itself). The twist (z) is left alone.
	//   heavy: the bones' damping, 1 - (1 - d) / 10 at +1 (0.95 -> 0.995), 1 - (1 - d) x 10 at -1 (0.95 -> 0.5).
	// Every bone-default and generic-constraint-default but those named anchor, rope, end and link (smpdress's rope
	// templates) is a cloth template. Other slots are left as they are.
	inline bool IsClothTemplate(const std::string& label, const char* kind)
	{
		size_t n = strlen(kind);
		if (label.compare(0, n, kind) != 0 || label.size() <= n || label[n] != ' ') return false;
		std::string name = label.substr(n + 1);
		return name != "anchor" && name != "rope" && name != "end" && name != "link";
	}

	inline void ApplyMasters(Doc& d, float stiff, float heavy)
	{
		for (auto& b : d.blocks) {
			bool bone = IsClothTemplate(b.label, "bone-default"), joint = IsClothTemplate(b.label, "generic-constraint-default");
			if (!bone && !joint) continue;
			for (auto& f : b.fields) {
				if (bone && (f.label == "linearDamping" || f.label == "angularDamping")) {
					for (int s : f.slots) {
						float o = d.slots[s].original;
						float v = 1.0f - (1.0f - o) * std::pow(10.0f, -heavy);
						d.slots[s].value = heavy == 0 ? o : std::clamp(v, 0.0f, 0.995f);
					}
				}
				if (joint && f.label == "angularStiffness") {
					for (int s : f.slots) {
						float o = d.slots[s].original;
						float v = o > 0 ? o * std::pow(10.0f, stiff) : (stiff > 0 ? 2.0f * stiff : 0.0f);
						d.slots[s].value = stiff == 0 ? o : v;
					}
				}
				if (joint && (f.label == "angularLowerLimit" || f.label == "angularUpperLimit") && f.slots.size() == 3) {
					for (int k = 0; k < 2; k++) {   // x and y swing
						auto& sl = d.slots[f.slots[k]];
						float o = sl.original, a = std::fabs(o) * std::pow(2.5f, -stiff);
						a = std::min(a, std::max(1.5f, std::fabs(o)));
						sl.value = stiff == 0 ? o : (o < 0 ? -a : a);
					}
				}
			}
		}
	}
}

namespace xmledit
{
	// The third master slider: calm -1 .. +1 lively; 0 is the file. Sets the cloth joints' damping (angularDamping
	// of the cloth generic-constraint-defaults), x10 at -1 (calm: the joints' swing is braked, jitter dies out),
	// /10 at +1 (lively). A joint without damping in the file gets 0.5 x calm at the calm end.
	inline void ApplyCalm(Doc& d, float lively)
	{
		for (auto& b : d.blocks) {
			if (!IsClothTemplate(b.label, "generic-constraint-default")) continue;
			for (auto& f : b.fields) {
				if (f.label != "angularDamping") continue;
				for (int s : f.slots) {
					float o = d.slots[s].original;
					float v = o > 0 ? o * std::pow(10.0f, -lively) : (lively < 0 ? -0.5f * lively : 0.0f);
					d.slots[s].value = lively == 0 ? o : v;
				}
			}
		}
	}

	// Which bones each constraint template moves (the bodyA of every generic-constraint naming it), for the jitter
	// readout.
	inline std::vector<std::pair<std::string, std::vector<std::string>>> TemplateBodies(const Doc& d)
	{
		std::vector<std::pair<std::string, std::vector<std::string>>> out;
		auto get = [&](size_t a, size_t e, const char* name) {
			std::string key = std::string(" ") + name + "=\"";
			size_t p = d.text.find(key, a);
			if (p == std::string::npos || p > e) return std::string();
			p += key.size();
			size_t q = d.text.find('"', p);
			return q == std::string::npos || q > e ? std::string() : d.text.substr(p, q - p);
		};
		size_t i = 0;
		while ((i = d.text.find("<generic-constraint ", i)) != std::string::npos) {
			size_t e = d.text.find('>', i);
			if (e == std::string::npos) break;
			std::string t = get(i, e, "template"), body = get(i, e, "bodyA");
			if (!t.empty() && !body.empty()) {
				auto it = std::find_if(out.begin(), out.end(), [&](auto& p) { return p.first == t; });
				if (it == out.end()) { out.push_back({ t, {} }); it = out.end() - 1; }
				it->second.push_back(body);
			}
			i = e;
		}
		return out;
	}

	// (2026-11-14 user: rebuilds should remember the Bone values changes.) Every editable value of a file by a name that
	// a rebuild keeps (the Maker builds the same names again), as text:
	//   s|<block>#<n>|<field>#<m>|<k>   a number (the n-th block of that label, its m-th field of that label, component k)
	//   l|<bodyA>|<bodyB>                a chain constraint: "stiff lively sway removed"
	//   t|<kind>|<shape>                 a collision shape's tags: "tags;ignores;only", each comma separated
	//   b|<bone>                         a bone's impact sounds: "light files;hard files;speed,hard speed,volume;set flags"
	inline std::map<std::string, std::string> Values(const Doc& d)
	{
		std::map<std::string, std::string> out;
		char b[96];
		std::map<std::string, int> blockSeen;
		for (auto& bl : d.blocks) {
			const int n = blockSeen[bl.label]++;
			std::map<std::string, int> fieldSeen;
			for (auto& f : bl.fields) {
				const int m = fieldSeen[f.label]++;
				for (size_t k = 0; k < f.slots.size(); k++) {
					snprintf(b, sizeof b, "%g", d.slots[f.slots[k]].value);
					out["s|" + bl.label + "#" + std::to_string(n) + "|" + f.label + "#" + std::to_string(m) + "|" + std::to_string(k)] = b;
				}
			}
		}
		for (auto& c : d.chains)
			for (auto& l : c.links) {
				snprintf(b, sizeof b, "%g %g %g %d", l.stiff, l.lively, l.sway, l.removed ? 1 : 0);
				out["l|" + l.bodyA + "|" + l.bodyB] = b;
			}
		auto join = [](const std::vector<std::string>& v) { std::string s; for (auto& x : v) s += (s.empty() ? "" : ",") + x; return s; };
		for (auto& s : d.shapes) out["t|" + s.kind + "|" + s.name] = join(s.lists[0]) + ";" + join(s.lists[1]) + ";" + join(s.lists[2]);
		for (auto& s : d.sounds) {
			if (!s.editable) continue;
			snprintf(b, sizeof b, "%g,%g,%g;%d%d%d", s.values[0], s.values[1], s.values[2], s.set[0], s.set[1], s.set[2]);
			out["b|" + s.name] = join(s.files[0]) + ";" + join(s.files[1]) + ";" + b;
		}
		return out;
	}

	// Puts named values (Values' form) into a file just read: each that it has, by its name. Returns how many were put
	// in; `missing` counts the names it does not have (a shape or chain no longer built).
	inline int ApplyValues(Doc& d, const std::map<std::string, std::string>& values, int& missing)
	{
		auto split = [](const std::string& s, char sep) { std::vector<std::string> v; size_t a = 0; for (size_t e; (e = s.find(sep, a)) != std::string::npos; a = e + 1) v.push_back(s.substr(a, e - a)); v.push_back(s.substr(a)); return v; };
		auto list = [&](const std::string& s) { std::vector<std::string> v; if (!s.empty()) v = split(s, ','); return v; };
		std::map<std::string, std::string> left = values;
		int applied = 0;
		std::map<std::string, int> blockSeen;
		for (auto& bl : d.blocks) {
			const int n = blockSeen[bl.label]++;
			std::map<std::string, int> fieldSeen;
			for (auto& f : bl.fields) {
				const int m = fieldSeen[f.label]++;
				for (size_t k = 0; k < f.slots.size(); k++) {
					auto it = left.find("s|" + bl.label + "#" + std::to_string(n) + "|" + f.label + "#" + std::to_string(m) + "|" + std::to_string(k));
					if (it == left.end()) continue;
					d.slots[f.slots[k]].value = (float)atof(it->second.c_str());
					left.erase(it); applied++;
				}
			}
		}
		for (auto& c : d.chains) {
			for (auto& l : c.links) {
				auto it = left.find("l|" + l.bodyA + "|" + l.bodyB);
				if (it == left.end()) continue;
				int removed = 0;
				sscanf_s(it->second.c_str(), "%f %f %f %d", &l.stiff, &l.lively, &l.sway, &removed);
				l.removed = removed != 0;
				left.erase(it); applied++;
			}
			if (!c.links.empty()) { c.stiff = c.links[0].stiff; c.lively = c.links[0].lively; c.sway = c.links[0].sway; }   // the chain sliders show its first link's
		}
		for (auto& s : d.shapes) {
			auto it = left.find("t|" + s.kind + "|" + s.name);
			if (it == left.end()) continue;
			auto p = split(it->second, ';');
			for (int k = 0; k < TagShape::kLists && k < (int)p.size(); k++) s.lists[k] = list(p[k]);
			left.erase(it); applied++;
		}
		for (auto& s : d.sounds) {
			if (!s.editable) continue;
			auto it = left.find("b|" + s.name);
			if (it == left.end()) continue;
			auto p = split(it->second, ';');
			if (p.size() >= 4) {
				s.files[0] = list(p[0]); s.files[1] = list(p[1]);
				sscanf_s(p[2].c_str(), "%f,%f,%f", &s.values[0], &s.values[1], &s.values[2]);
				for (int k = 0; k < SoundBone::kValues && k < (int)p[3].size(); k++) s.set[k] = p[3][k] == '1';
			}
			left.erase(it); applied++;
		}
		missing = (int)left.size();
		return applied;
	}
}
