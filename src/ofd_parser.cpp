#include "ofd_parser.h"

#include "xml_dom_utils.h"
#include "embedded_object_extractor.h"
#include "metadata.h"
#include "misc.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

using namespace doctotext;
using namespace doctotext::xml_dom_utils;

namespace
{
	struct Matrix2D
	{
		double a, b, c, d, e, f;
		Matrix2D() : a(1.0), b(0.0), c(0.0), d(1.0), e(0.0), f(0.0) {}
		Matrix2D(double a_, double b_, double c_, double d_, double e_, double f_)
			: a(a_), b(b_), c(c_), d(d_), e(e_), f(f_) {}

		Matrix2D multiply(const Matrix2D& rhs) const
		{
			return Matrix2D(
				a * rhs.a + c * rhs.b,
				b * rhs.a + d * rhs.b,
				a * rhs.c + c * rhs.d,
				b * rhs.c + d * rhs.d,
				a * rhs.e + c * rhs.f + e,
				b * rhs.e + d * rhs.f + f
			);
		}

		static Matrix2D translate(double tx, double ty)
		{
			return Matrix2D(1.0, 0.0, 0.0, 1.0, tx, ty);
		}

		void transform(double x, double y, double& out_x, double& out_y) const
		{
			out_x = a * x + c * y + e;
			out_y = b * x + d * y + f;
		}
	};

	struct Box
	{
		double x, y, w, h;
		bool valid;
		Box() : x(0.0), y(0.0), w(0.0), h(0.0), valid(false) {}
	};

	struct TextFragment
	{
		double px;
		double py;
		double end_px;
		double font_size_mm;
		size_t seq;
		std::string text;
	};

	struct VisualLine
	{
		double anchor_y;
		double anchor_sz;
		std::vector<TextFragment> frags;
	};

	struct OfdResourceMaps
	{
		std::map<std::string, std::string> multimedia_paths;
		std::map<std::string, xmlNodePtr> composite_nodes;
		std::vector<xmlDocPtr> owned_docs;

		~OfdResourceMaps()
		{
			for (size_t i = 0; i < owned_docs.size(); ++i)
			{
				if (owned_docs[i])
					xmlFreeDoc(owned_docs[i]);
			}
		}
	};

	double parseDoubleStr(const std::string& raw)
	{
		if (raw.empty())
			return 0.0;
		char* endp = NULL;
		return std::strtod(raw.c_str(), &endp);
	}

	Box parseBox(const std::string& raw)
	{
		Box box;
		if (raw.empty())
			return box;
		double vals[4] = {0.0, 0.0, 0.0, 0.0};
		if (std::sscanf(raw.c_str(), "%lf %lf %lf %lf", &vals[0], &vals[1], &vals[2], &vals[3]) == 4)
		{
			box.x = vals[0];
			box.y = vals[1];
			box.w = vals[2];
			box.h = vals[3];
			box.valid = true;
		}
		return box;
	}

	Matrix2D parseMatrix(const std::string& raw)
	{
		if (raw.empty())
			return Matrix2D();
		double v[6] = {1.0, 0.0, 0.0, 1.0, 0.0, 0.0};
		if (std::sscanf(raw.c_str(), "%lf %lf %lf %lf %lf %lf",
		                &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6)
		{
			return Matrix2D(v[0], v[1], v[2], v[3], v[4], v[5]);
		}
		return Matrix2D();
	}

	// Expands OFD ST_Array values including run-length tokens "g <count> <value>".
	std::vector<double> parseOfdArray(const std::string& raw)
	{
		std::vector<double> out;
		if (raw.empty())
			return out;
		std::istringstream iss(raw);
		std::string tok;
		while (iss >> tok)
		{
			if (tok == "g")
			{
				long count = 0;
				double val = 0.0;
				if ((iss >> count >> val) && count > 0 && count <= 100000)
				{
					out.insert(out.end(), static_cast<size_t>(count), val);
				}
			}
			else
			{
				char* endp = NULL;
				double v = std::strtod(tok.c_str(), &endp);
				if (endp != tok.c_str())
					out.push_back(v);
			}
		}
		return out;
	}

	std::vector<std::pair<size_t, size_t> > splitUtf8Chars(const std::string& s)
	{
		std::vector<std::pair<size_t, size_t> > spans;
		size_t i = 0;
		while (i < s.size())
		{
			unsigned char c = static_cast<unsigned char>(s[i]);
			size_t len = 1;
			if ((c & 0x80u) == 0)
				len = 1;
			else if ((c & 0xE0u) == 0xC0u)
				len = 2;
			else if ((c & 0xF0u) == 0xE0u)
				len = 3;
			else if ((c & 0xF8u) == 0xF0u)
				len = 4;
			if (i + len > s.size())
				len = s.size() - i;
			spans.push_back(std::make_pair(i, len));
			i += len;
		}
		return spans;
	}

	bool endsWithWhitespace(const std::string& s)
	{
		if (s.empty())
			return false;
		unsigned char c = static_cast<unsigned char>(s[s.size() - 1]);
		return c == ' ' || c == '\t' || c == '\n' || c == '\r';
	}

	bool startsWithWhitespace(const std::string& s)
	{
		if (s.empty())
			return false;
		unsigned char c = static_cast<unsigned char>(s[0]);
		return c == ' ' || c == '\t' || c == '\n' || c == '\r';
	}

	bool isOnlySpaces(const std::string& s)
	{
		for (size_t i = 0; i < s.size(); ++i)
		{
			unsigned char c = static_cast<unsigned char>(s[i]);
			if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
				return false;
		}
		return true;
	}

	bool openZip(const std::string* file_name,
	             const char* buffer,
	             size_t buffer_size,
	             DocToTextUnzip& zipfile,
	             std::ostream& log_stream)
	{
		zipfile.setLogStream(log_stream);
		if (buffer != NULL && buffer_size > 0)
			zipfile.setBuffer(buffer, buffer_size);
		else if (file_name != NULL && !file_name->empty())
			zipfile.setArchiveFile(*file_name);
		else
			return false;
		if (!zipfile.open())
			return false;
		zipfile.loadDirectory();
		return true;
	}

	void loadResourceXml(DocToTextUnzip& zipfile,
	                     const std::string& res_zip_path,
	                     XmlParseMode mode,
	                     bool manage_xml_parser,
	                     bool has_password,
	                     const std::string& password,
	                     OfdResourceMaps& maps,
	                     bool& out_encrypted)
	{
		if (res_zip_path.empty())
			return;
		std::string xml;
		bool enc = false;
		if (!readZipEntryAuto(zipfile, res_zip_path, has_password, password, xml, enc))
		{
			if (enc)
				out_encrypted = true;
			return;
		}
		xmlDocPtr doc = parseXmlBuffer(xml, mode, manage_xml_parser);
		if (!doc)
			return;
		maps.owned_docs.push_back(doc);
		xmlNodePtr root = xmlDocGetRootElement(doc);
		if (!root)
			return;

		std::string res_dir = dirOfZipPath(res_zip_path);
		std::string base_loc = xmlAttrValue(root, "BaseLoc");
		std::string media_base = res_dir;
		if (!base_loc.empty())
		{
			if (base_loc[base_loc.size() - 1] != '/')
				base_loc += '/';
			media_base = resolveZipPath(res_dir, base_loc);
		}

		for (xmlNodePtr sec = root->children; sec != NULL; sec = sec->next)
		{
			if (sec->type != XML_ELEMENT_NODE)
				continue;
			std::string sec_name = xmlLocalName(sec);
			if (sec_name == "MultiMedias")
			{
				for (xmlNodePtr mm = sec->children; mm != NULL; mm = mm->next)
				{
					if (mm->type != XML_ELEMENT_NODE || xmlLocalName(mm) != "MultiMedia")
						continue;
					std::string id = xmlAttrValue(mm, "ID");
					if (id.empty())
						continue;
					for (xmlNodePtr ch = mm->children; ch != NULL; ch = ch->next)
					{
						if (ch->type == XML_ELEMENT_NODE && xmlLocalName(ch) == "MediaFile")
						{
							std::string loc = trimAscii(xmlNodeText(ch));
							if (!loc.empty())
								maps.multimedia_paths[id] = resolveZipPath(media_base, loc);
						}
					}
				}
			}
			else if (sec_name == "CompositeGraphicUnits")
			{
				for (xmlNodePtr cg = sec->children; cg != NULL; cg = cg->next)
				{
					if (cg->type != XML_ELEMENT_NODE || xmlLocalName(cg) != "CompositeGraphicUnit")
						continue;
					std::string id = xmlAttrValue(cg, "ID");
					if (!id.empty())
						maps.composite_nodes[id] = cg;
				}
			}
		}
	}

	std::string formatOfdLayoutLines(std::vector<TextFragment>& frags, const FormattingStyle& formatting)
	{
		if (frags.empty())
			return "";

		std::sort(frags.begin(), frags.end(), [](const TextFragment& a, const TextFragment& b) {
			if (std::abs(a.py - b.py) > 0.01)
				return a.py < b.py;
			if (std::abs(a.px - b.px) > 0.01)
				return a.px < b.px;
			return a.seq < b.seq;
		});

		std::vector<VisualLine> lines;
		for (size_t i = 0; i < frags.size(); ++i)
		{
			const TextFragment& f = frags[i];
			if (f.text.empty())
				continue;
			// Try attaching to an existing nearby line (check from end backward over close Y window)
			int target_idx = -1;
			double best_dy = 1e9;
			for (int k = static_cast<int>(lines.size()) - 1; k >= 0; --k)
			{
				double dy = std::abs(f.py - lines[k].anchor_y);
				double tol = std::max(1.2, 0.45 * std::min(f.font_size_mm, lines[k].anchor_sz));
				if (dy <= tol && dy < best_dy)
				{
					best_dy = dy;
					target_idx = k;
				}
				if (f.py - lines[k].anchor_y > std::max(6.0, 2.0 * f.font_size_mm))
					break;
			}
			if (target_idx >= 0)
			{
				lines[target_idx].frags.push_back(f);
			}
			else
			{
				VisualLine vl;
				vl.anchor_y = f.py;
				vl.anchor_sz = f.font_size_mm;
				vl.frags.push_back(f);
				lines.push_back(vl);
			}
		}

		std::string out;
		for (size_t li = 0; li < lines.size(); ++li)
		{
			std::vector<TextFragment>& row = lines[li].frags;
			std::sort(row.begin(), row.end(), [](const TextFragment& a, const TextFragment& b) {
				if (std::abs(a.px - b.px) > 0.05)
					return a.px < b.px;
				return a.seq < b.seq;
			});

			std::string line_str;
			double prev_end = -1e9;
			double prev_sz = lines[li].anchor_sz;
			bool has_prev = false;
			for (size_t fi = 0; fi < row.size(); ++fi)
			{
				const TextFragment& rf = row[fi];
				// Skip pure whitespace fragments if we will infer spacing via gap, OR keep single space
				if (has_prev)
				{
					double gap = rf.px - prev_end;
					double unit = std::max(1.5, std::min(prev_sz, rf.font_size_mm));
					if (!endsWithWhitespace(line_str) && !startsWithWhitespace(rf.text))
					{
						if (gap > unit * 2.0 && formatting.table_style != TABLE_STYLE_ONE_COL && !formatting.compact_whitespace)
							line_str += '\t';
						else if (gap > unit * 0.45)
							line_str += ' ';
					}
				}
				if (!(isOnlySpaces(rf.text) && has_prev && endsWithWhitespace(line_str)))
					line_str += rf.text;
				if (!has_prev || rf.end_px > prev_end)
					prev_end = rf.end_px;
				prev_sz = rf.font_size_mm;
				has_prev = true;
			}

			if (!line_str.empty() && !isOnlySpaces(line_str))
			{
				if (!out.empty())
				{
					out += '\n';
					if (!formatting.compact_whitespace && li > 0)
					{
						double vgap = lines[li].anchor_y - lines[li - 1].anchor_y;
						double lsz = std::max(2.0, std::min(lines[li].anchor_sz, lines[li - 1].anchor_sz));
						if (vgap > lsz * 2.3)
							out += '\n';
					}
				}
				out += line_str;
			}
		}
		if (!out.empty())
			out += '\n';
		return out;
	}
} // namespace

struct OFDParser::Implementation
{
	const char* m_buffer;
	size_t m_buffer_size;
	std::string m_file_name;
	bool m_verbose_logging;
	std::ostream* m_log_stream;
	bool m_manage_xml_parser;
	ImageParserCallback m_image_callback;
	void* m_image_user_data;
	bool m_has_password;
	std::string m_password;
	bool m_error;
	bool m_encrypted;
	std::vector<Link> m_links;

	Implementation()
		: m_buffer(NULL),
		  m_buffer_size(0),
		  m_verbose_logging(false),
		  m_log_stream(&std::cerr),
		  m_manage_xml_parser(true),
		  m_image_callback(NULL),
		  m_image_user_data(NULL),
		  m_has_password(false),
		  m_error(false),
		  m_encrypted(false)
	{
	}

	void extractTextObject(xmlNodePtr text_obj,
	                       const Matrix2D& parent_ctm,
	                       std::vector<TextFragment>& out_frags,
	                       size_t& seq_counter)
	{
		Box box = parseBox(xmlAttrValue(text_obj, "Boundary"));
		double bw = box.valid ? box.w : 0.0;
		double bh = box.valid ? box.h : 0.0;

		Matrix2D boundary_ctm = box.valid ? parent_ctm.multiply(Matrix2D::translate(box.x, box.y)) : parent_ctm;
		Matrix2D obj_ctm = boundary_ctm.multiply(parseMatrix(xmlAttrValue(text_obj, "CTM")));
		double size_attr = parseDoubleStr(xmlAttrValue(text_obj, "Size"));
		double scale_y = std::hypot(obj_ctm.c, obj_ctm.d);
		if (scale_y < 1e-6) scale_y = 1.0;
		double b_scale_y = std::hypot(boundary_ctm.c, boundary_ctm.d);
		if (b_scale_y < 1e-6) b_scale_y = 1.0;
		double eff_sz = (size_attr > 0.0) ? (size_attr * scale_y) : (bh > 0.0 ? bh * b_scale_y : 3.5);
		if (eff_sz < 0.5)
			eff_sz = 3.5;

		double b_right_x = 0.0;
		if (bw > 0.0)
		{
			double b_right_y = 0.0;
			boundary_ctm.transform(bw, 0.0, b_right_x, b_right_y);
		}

		std::vector<xmlNodePtr> text_codes;
		for (xmlNodePtr ch = text_obj->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE && xmlLocalName(ch) == "TextCode")
				text_codes.push_back(ch);
		}

		for (size_t tc_idx = 0; tc_idx < text_codes.size(); ++tc_idx)
		{
			xmlNodePtr tc = text_codes[tc_idx];
			std::string raw_text = xmlNodeText(tc);
			if (raw_text.empty())
				continue;

			double cx = parseDoubleStr(xmlAttrValue(tc, "X"));
			double cy = parseDoubleStr(xmlAttrValue(tc, "Y"));
			std::vector<double> dx = parseOfdArray(xmlAttrValue(tc, "DeltaX"));
			std::vector<double> dy = parseOfdArray(xmlAttrValue(tc, "DeltaY"));
			std::vector<std::pair<size_t, size_t> > chars = splitUtf8Chars(raw_text);
			if (chars.empty())
				continue;

			// If no DeltaX/DeltaY splits are triggered, emit cleanly as one run
			bool can_fast_emit = dy.empty() && dx.empty();
			if (!can_fast_emit)
			{
				double raw_sz = (size_attr > 0.0) ? size_attr : (eff_sz / scale_y);
				size_t run_start_idx = 0;
				double run_start_cx = cx;
				double run_start_cy = cy;
				double cur_cx = cx;
				double cur_cy = cy;

				for (size_t ci = 0; ci < chars.size(); ++ci)
				{
					double step_x = (ci < dx.size()) ? dx[ci] : 0.0;
					double step_y = (ci < dy.size()) ? dy[ci] : 0.0;
					bool last_char = (ci + 1 == chars.size());
					bool jump_split = !last_char &&
						(std::abs(step_y) > 0.35 * raw_sz ||
						 step_x > 1.8 * raw_sz ||
						 step_x < -0.5 * raw_sz);

					if (last_char || jump_split)
					{
						size_t b0 = chars[run_start_idx].first;
						size_t b1 = chars[ci].first + chars[ci].second;
						std::string piece = raw_text.substr(b0, b1 - b0);
						double px0, py0, px1, py1;
						obj_ctm.transform(run_start_cx, run_start_cy, px0, py0);
						obj_ctm.transform(cur_cx, cur_cy, px1, py1);
						TextFragment frag;
						frag.px = px0;
						frag.py = py0;
						double span_end = px1 + eff_sz * 0.85;
						if (run_start_idx == 0 && last_char && text_codes.size() == 1 && bw > 0.0 && b_right_x > span_end)
							span_end = b_right_x;
						frag.end_px = span_end;
						frag.font_size_mm = eff_sz;
						frag.seq = seq_counter++;
						frag.text = piece;
						out_frags.push_back(frag);

						run_start_idx = ci + 1;
						cur_cx += step_x;
						cur_cy += step_y;
						run_start_cx = cur_cx;
						run_start_cy = cur_cy;
					}
					else
					{
						cur_cx += step_x;
						cur_cy += step_y;
					}
				}
			}
			else
			{
				double px, py;
				obj_ctm.transform(cx, cy, px, py);
				TextFragment frag;
				frag.px = px;
				frag.py = py;
				double est_w = static_cast<double>(chars.size()) * eff_sz * 0.65;
				frag.end_px = (text_codes.size() == 1 && bw > 0.0 && b_right_x > px + est_w) ? b_right_x : (px + est_w);
				frag.font_size_mm = eff_sz;
				frag.seq = seq_counter++;
				frag.text = raw_text;
				out_frags.push_back(frag);
			}
		}
	}

	void extractPageItems(xmlNodePtr container,
	                      DocToTextUnzip& zipfile,
	                      const OfdResourceMaps& res_maps,
	                      const FormattingStyle& formatting,
	                      const Matrix2D& parent_ctm,
	                      std::vector<TextFragment>& out_frags,
	                      std::vector<Link>& out_links,
	                      size_t& seq_counter,
	                      std::set<std::string>& seen_images,
	                      bool& out_encrypted,
	                      int comp_depth = 0)
	{
		if (!container || comp_depth > 8)
			return;
		for (xmlNodePtr node = container->children; node != NULL; node = node->next)
		{
			if (node->type != XML_ELEMENT_NODE)
				continue;
			std::string name = xmlLocalName(node);
			if (name == "TextObject")
			{
				extractTextObject(node, parent_ctm, out_frags, seq_counter);
				extractActionsLinks(node, out_links);
			}
			else if (name == "PageBlock" || name == "Layer" || name == "Content" || name == "Appearance")
			{
				Box bb = parseBox(xmlAttrValue(node, "Boundary"));
				Matrix2D blk_ctm = bb.valid ? parent_ctm.multiply(Matrix2D::translate(bb.x, bb.y)) : parent_ctm;
				blk_ctm = blk_ctm.multiply(parseMatrix(xmlAttrValue(node, "CTM")));
				extractPageItems(node, zipfile, res_maps, formatting, blk_ctm, out_frags, out_links, seq_counter, seen_images, out_encrypted, comp_depth);
			}
			else if (name == "CompositeObject")
			{
				std::string res_id = xmlAttrValue(node, "ResourceID");
				std::map<std::string, xmlNodePtr>::const_iterator it = res_maps.composite_nodes.find(res_id);
				if (it != res_maps.composite_nodes.end())
				{
					Box cb = parseBox(xmlAttrValue(node, "Boundary"));
					Matrix2D comp_ctm = cb.valid ? parent_ctm.multiply(Matrix2D::translate(cb.x, cb.y)) : parent_ctm;
					comp_ctm = comp_ctm.multiply(parseMatrix(xmlAttrValue(node, "CTM")));
					for (xmlNodePtr c = it->second->children; c != NULL; c = c->next)
					{
						if (c->type == XML_ELEMENT_NODE && xmlLocalName(c) == "Content")
						{
							extractPageItems(c, zipfile, res_maps, formatting, comp_ctm, out_frags, out_links, seq_counter, seen_images, out_encrypted, comp_depth + 1);
						}
					}
				}
			}
			else if (name == "ImageObject")
			{
				extractActionsLinks(node, out_links);
				if (m_image_callback && formatting.parse_document_images)
				{
					std::string res_id = xmlAttrValue(node, "ResourceID");
					std::map<std::string, std::string>::const_iterator it = res_maps.multimedia_paths.find(res_id);
					if (it != res_maps.multimedia_paths.end() && !it->second.empty())
					{
						const std::string& media_path = it->second;
						// Avoid re-running OCR on identical resource inside the same page if repeated
						if (seen_images.find(media_path) == seen_images.end())
						{
							std::string img_bytes;
							bool img_enc = false;
							if (readZipEntryBounded(zipfile, media_path, m_has_password, m_password, kMaxDocumentImageBytes, img_bytes, img_enc) &&
							    !img_bytes.empty())
							{
								seen_images.insert(media_path);
								std::string ocr = m_image_callback(media_path, img_bytes.data(), img_bytes.size(), m_image_user_data);
								ocr = trimAscii(ocr);
								if (!ocr.empty())
								{
									Box ib = parseBox(xmlAttrValue(node, "Boundary"));
									double ix = 0.0, iy = 10000.0, ix_end = 100.0;
									if (ib.valid)
									{
										double iy_end = 10000.0;
										Matrix2D img_ctm = parent_ctm.multiply(Matrix2D::translate(ib.x, ib.y));
										img_ctm.transform(0.0, 0.0, ix, iy);
										img_ctm.transform(ib.w, 0.0, ix_end, iy_end);
									}
									else
									{
										parent_ctm.transform(0.0, 10000.0, ix, iy);
										ix_end = ix + 100.0;
									}
									TextFragment frag;
									frag.px = ix;
									frag.py = iy;
									frag.end_px = ix_end;
									frag.font_size_mm = 4.0;
									frag.seq = seq_counter++;
									frag.text = ocr;
									out_frags.push_back(frag);
								}
							}
							else if (img_enc)
							{
								out_encrypted = true;
							}
						}
					}
				}
			}
			else if (name == "Actions" || name == "Action")
			{
				extractActionsLinks(node, out_links);
			}
		}
	}

	void extractActionsLinks(xmlNodePtr node, std::vector<Link>& out_links)
	{
		if (!node)
			return;
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string name = xmlLocalName(ch);
			if (name == "URI")
			{
				std::string uri = xmlAttrValue(ch, "URI");
				if (!uri.empty())
					out_links.push_back(Link(uri, uri, 0));
			}
			else if (name == "Actions" || name == "Action")
			{
				extractActionsLinks(ch, out_links);
			}
		}
	}

	void collectOutlinesAndBookmarks(xmlNodePtr node, std::string& out_text, bool is_outline)
	{
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string name = xmlLocalName(ch);
			if (is_outline && name == "OutlineElem")
			{
				std::string title = trimAscii(xmlAttrValue(ch, "Title"));
				if (!title.empty())
					appendParagraphBlock(out_text, title);
				collectOutlinesAndBookmarks(ch, out_text, true);
			}
			else if (!is_outline && name == "Bookmark")
			{
				std::string bname = trimAscii(xmlAttrValue(ch, "Name"));
				if (!bname.empty())
					appendParagraphBlock(out_text, bname);
			}
		}
	}

	std::string formatOfdComment(const std::string& author, const std::string& time_str, const std::string& body)
	{
		std::string res = "\n[[[COMMENT BY " + author + " (" + time_str + ")]]]\n" + body;
		if (body.empty() || body[body.size() - 1] != '\n')
			res += '\n';
		res += "[[[---]]]\n";
		return res;
	}

	void processPageAnnotations(DocToTextUnzip& zipfile,
	                            const std::string& annot_loc,
	                            const OfdResourceMaps& res_maps,
	                            XmlParseMode mode,
	                            const FormattingStyle& formatting,
	                            std::string& out_annots,
	                            std::vector<Link>& out_links,
	                            bool& out_encrypted)
	{
		std::string xml;
		bool enc = false;
		if (!readZipEntryAuto(zipfile, annot_loc, m_has_password, m_password, xml, enc))
		{
			if (enc) out_encrypted = true;
			return;
		}
		XmlDocGuard doc(parseXmlBuffer(xml, mode, m_manage_xml_parser));
		if (!doc.doc)
			return;
		xmlNodePtr root = xmlDocGetRootElement(doc.doc);
		if (!root)
			return;
		for (xmlNodePtr node = root->children; node != NULL; node = node->next)
		{
			if (node->type != XML_ELEMENT_NODE || xmlLocalName(node) != "Annot")
				continue;
			std::string creator = xmlAttrValue(node, "Creator");
			std::string mod_date = xmlAttrValue(node, "LastModDate");
			std::string body;
			std::vector<TextFragment> frags;
			size_t seq = 0;
			std::set<std::string> seen_imgs;
			for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE)
					continue;
				std::string cn = xmlLocalName(ch);
				if (cn == "Remark")
				{
					std::string r = trimAscii(xmlNodeText(ch));
					if (!r.empty())
						appendParagraphBlock(body, r);
				}
				else if (cn == "Appearance")
				{
					extractPageItems(ch, zipfile, res_maps, formatting, Matrix2D(), frags, out_links, seq, seen_imgs, out_encrypted);
				}
			}
			std::string app_text = trimAscii(formatOfdLayoutLines(frags, formatting));
			if (!app_text.empty())
				appendParagraphBlock(body, app_text);
			if (!body.empty())
				out_annots += formatOfdComment(creator, mod_date, body);
		}
	}

	void processAttachments(DocToTextUnzip& zipfile,
	                        const std::string& attach_xml_path,
	                        XmlParseMode mode,
	                        const FormattingStyle& formatting,
	                        std::string& out_attach_text,
	                        bool& out_encrypted)
	{
		if (attach_xml_path.empty())
			return;
		std::string xml;
		bool enc = false;
		if (!readZipEntryAuto(zipfile, attach_xml_path, m_has_password, m_password, xml, enc))
		{
			if (enc) out_encrypted = true;
			return;
		}
		XmlDocGuard doc(parseXmlBuffer(xml, mode, m_manage_xml_parser));
		if (!doc.doc)
			return;
		xmlNodePtr root = xmlDocGetRootElement(doc.doc);
		if (!root)
			return;
		std::string base_dir = dirOfZipPath(attach_xml_path);

		EmbeddedExtractionContext local_ctx;
		EmbeddedExtractionContext* ctx = EmbeddedExtractionContext::current();
		if (ctx == NULL)
		{
			local_ctx.formatting = formatting;
			local_ctx.xml_parse_mode = mode;
			local_ctx.manage_xml_parser = m_manage_xml_parser;
			local_ctx.verbose_logging = m_verbose_logging;
			local_ctx.log_stream = m_log_stream;
			local_ctx.image_callback = m_image_callback;
			local_ctx.image_user_data = m_image_user_data;
			local_ctx.has_password = m_has_password;
			local_ctx.password = m_password;
			ctx = &local_ctx;
		}

		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "Attachment")
				continue;
			std::string name = xmlAttrValue(ch, "Name");
			std::string file_loc;
			for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
			{
				if (sub->type == XML_ELEMENT_NODE && xmlLocalName(sub) == "FileLoc")
					file_loc = trimAscii(xmlNodeText(sub));
			}
			if (!name.empty())
				appendParagraphBlock(out_attach_text, name);
			if (formatting.parse_embedded_files && !file_loc.empty())
			{
				std::string resolved = resolveZipPath(base_dir, file_loc);
				std::string bytes;
				bool f_enc = false;
				if (readZipEntryBounded(zipfile, resolved, m_has_password, m_password, ctx->max_bytes, bytes, f_enc) && !bytes.empty())
				{
					std::string hint = !name.empty() ? name : resolved;
					std::string nested;
					if (extractFromEmbeddedBuffer(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), hint, *ctx, nested) && !nested.empty())
					{
						appendParagraphBlock(out_attach_text, nested);
					}
				}
				else if (f_enc)
				{
					out_encrypted = true;
				}
			}
		}
	}

	void collectGenericXmlLeafText(xmlNodePtr node, std::string& out_text)
	{
		if (!node)
			return;
		bool has_elem_child = false;
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE)
			{
				has_elem_child = true;
				collectGenericXmlLeafText(ch, out_text);
			}
		}
		if (!has_elem_child)
		{
			std::string val = trimAscii(xmlNodeText(node));
			if (!val.empty())
				appendParagraphBlock(out_text, val);
		}
	}
};

OFDParser::OFDParser(const std::string& file_name)
{
	impl = new Implementation();
	impl->m_file_name = file_name;
}

OFDParser::OFDParser(const char* buffer, size_t size)
{
	impl = new Implementation();
	impl->m_file_name = "Memory buffer";
	impl->m_buffer = buffer;
	impl->m_buffer_size = size;
}

OFDParser::~OFDParser()
{
	delete impl;
}

void OFDParser::setVerboseLogging(bool verbose)
{
	impl->m_verbose_logging = verbose;
}

void OFDParser::setLogStream(std::ostream& log_stream)
{
	impl->m_log_stream = &log_stream;
}

void OFDParser::setManageXmlParser(bool manage)
{
	impl->m_manage_xml_parser = manage;
}

void OFDParser::setImageParserCallback(ImageParserCallback callback, void* user_data)
{
	impl->m_image_callback = callback;
	impl->m_image_user_data = user_data;
}

void OFDParser::setPassword(const std::string& password)
{
	impl->m_password = password;
	impl->m_has_password = true;
}

bool OFDParser::isOFD()
{
	impl->m_error = false;
	impl->m_encrypted = false;

	DocToTextUnzip zipfile;
	if (!openZip(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
		return false;

	std::string ofd_xml;
	bool enc = false;
	if (!readZipEntryAuto(zipfile, "OFD.xml", impl->m_has_password, impl->m_password, ofd_xml, enc))
	{
		if (enc)
		{
			impl->m_encrypted = true;
			zipfile.close();
			return true;
		}
		zipfile.close();
		return false;
	}
	zipfile.close();

	XmlDocGuard doc(parseXmlBuffer(ofd_xml, PARSE_XML, impl->m_manage_xml_parser));
	if (!doc.doc)
		return (ofd_xml.find("<ofd:OFD") != std::string::npos || ofd_xml.find("ofdspec.org") != std::string::npos);
	xmlNodePtr root = xmlDocGetRootElement(doc.doc);
	if (!root)
		return false;
	return xmlLocalName(root) == "OFD" || xmlNsHref(root).find("ofdspec.org") != std::string::npos;
}

bool OFDParser::isEncryptedFile()
{
	isOFD();
	if (impl->m_encrypted)
		return true;
	DocToTextUnzip zipfile;
	if (!openZip(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
		return false;
	bool has_enc = zipfile.hasEncryptedEntries();
	if (!has_enc)
	{
		zipfile.close();
		return false;
	}
	// Check if Document.xml or Page_0 is locked behind a non-empty password
	std::string probe;
	bool enc = false;
	if (!readZipEntryAuto(zipfile, "OFD.xml", impl->m_has_password, impl->m_password, probe, enc, 1) && enc)
	{
		zipfile.close();
		return true;
	}
	std::vector<std::string> files;
	zipfile.getFileList(files);
	for (size_t i = 0; i < files.size(); ++i)
	{
		if (zipfile.isEncryptedEntry(files[i]))
		{
			std::string dummy;
			bool e = false;
			if (!readZipEntryAuto(zipfile, files[i], impl->m_has_password, impl->m_password, dummy, e, 1) && e)
			{
				zipfile.close();
				return true;
			}
		}
	}
	zipfile.close();
	return false;
}

void OFDParser::getLinks(std::vector<Link>& links)
{
	links = impl->m_links;
}

std::string OFDParser::plainText(XmlParseMode mode, FormattingStyle& formatting)
{
	impl->m_error = false;
	impl->m_encrypted = false;
	impl->m_links.clear();

	DocToTextUnzip zipfile;
	if (!openZip(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
	{
		impl->m_error = true;
		return "";
	}

	std::string ofd_xml;
	bool enc = false;
	if (!readZipEntryAuto(zipfile, "OFD.xml", impl->m_has_password, impl->m_password, ofd_xml, enc))
	{
		impl->m_encrypted = enc;
		impl->m_error = true;
		zipfile.close();
		return "";
	}

	XmlDocGuard ofd_doc(parseXmlBuffer(ofd_xml, mode, impl->m_manage_xml_parser));
	if (!ofd_doc.doc)
	{
		impl->m_error = true;
		zipfile.close();
		return "";
	}
	xmlNodePtr ofd_root = xmlDocGetRootElement(ofd_doc.doc);
	if (!ofd_root)
	{
		impl->m_error = true;
		zipfile.close();
		return "";
	}

	std::string total_text;
	std::string extra_annots;
	std::string extra_aux;

	for (xmlNodePtr body = ofd_root->children; body != NULL; body = body->next)
	{
		if (body->type != XML_ELEMENT_NODE || xmlLocalName(body) != "DocBody")
			continue;

		std::string doc_root_loc;
		for (xmlNodePtr ch = body->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE && xmlLocalName(ch) == "DocRoot")
				doc_root_loc = resolveZipPath("", trimAscii(xmlNodeText(ch)));
		}
		if (doc_root_loc.empty())
			continue;

		std::string doc_xml;
		if (!readZipEntryAuto(zipfile, doc_root_loc, impl->m_has_password, impl->m_password, doc_xml, enc))
		{
			if (enc)
				impl->m_encrypted = true;
			impl->m_error = true;
			zipfile.close();
			return "";
		}

		XmlDocGuard doc_dom(parseXmlBuffer(doc_xml, mode, impl->m_manage_xml_parser));
		if (!doc_dom.doc)
			continue;
		xmlNodePtr doc_root = xmlDocGetRootElement(doc_dom.doc);
		if (!doc_root)
			continue;

		std::string doc_dir = dirOfZipPath(doc_root_loc);
		OfdResourceMaps res_maps;
		std::map<std::string, std::string> template_pages;
		std::vector<std::pair<std::string, std::string> > pages; // (ID, BaseLoc)
		std::string annotations_index_loc;
		std::string custom_tags_loc;
		std::string attachments_loc;
		std::string extensions_loc;
		std::string doc_outlines_text;
		std::string doc_bookmarks_text;

		for (xmlNodePtr sec = doc_root->children; sec != NULL; sec = sec->next)
		{
			if (sec->type != XML_ELEMENT_NODE)
				continue;
			std::string sname = xmlLocalName(sec);
			if (sname == "CommonData")
			{
				for (xmlNodePtr cd = sec->children; cd != NULL; cd = cd->next)
				{
					if (cd->type != XML_ELEMENT_NODE)
						continue;
					std::string cdn = xmlLocalName(cd);
					if (cdn == "PublicRes" || cdn == "DocumentRes")
					{
						loadResourceXml(zipfile, resolveZipPath(doc_dir, trimAscii(xmlNodeText(cd))), mode,
						                impl->m_manage_xml_parser, impl->m_has_password, impl->m_password,
						                res_maps, impl->m_encrypted);
					}
					else if (cdn == "TemplatePage")
					{
						std::string tid = xmlAttrValue(cd, "ID");
						std::string bloc = xmlAttrValue(cd, "BaseLoc");
						if (!tid.empty() && !bloc.empty())
							template_pages[tid] = resolveZipPath(doc_dir, bloc);
					}
				}
			}
			else if (sname == "Pages")
			{
				for (xmlNodePtr p = sec->children; p != NULL; p = p->next)
				{
					if (p->type == XML_ELEMENT_NODE && xmlLocalName(p) == "Page")
					{
						std::string pid = xmlAttrValue(p, "ID");
						std::string bloc = xmlAttrValue(p, "BaseLoc");
						if (!bloc.empty())
							pages.push_back(std::make_pair(pid, resolveZipPath(doc_dir, bloc)));
					}
				}
			}
			else if (sname == "Annotations")
			{
				annotations_index_loc = resolveZipPath(doc_dir, trimAscii(xmlNodeText(sec)));
			}
			else if (sname == "CustomTags")
			{
				custom_tags_loc = resolveZipPath(doc_dir, trimAscii(xmlNodeText(sec)));
			}
			else if (sname == "Attachments")
			{
				attachments_loc = resolveZipPath(doc_dir, trimAscii(xmlNodeText(sec)));
			}
			else if (sname == "Extensions")
			{
				extensions_loc = resolveZipPath(doc_dir, trimAscii(xmlNodeText(sec)));
			}
			else if (sname == "Outlines")
			{
				impl->collectOutlinesAndBookmarks(sec, doc_outlines_text, true);
			}
			else if (sname == "Bookmarks")
			{
				impl->collectOutlinesAndBookmarks(sec, doc_bookmarks_text, false);
			}
			else if (sname == "Actions")
			{
				impl->extractActionsLinks(sec, impl->m_links);
			}
		}

		// Map PageID -> Annotation XML path if Annotations.xml exists
		std::map<std::string, std::vector<std::string> > page_annots;
		if (!annotations_index_loc.empty())
		{
			std::string ann_idx_xml;
			bool a_enc = false;
			if (readZipEntryAuto(zipfile, annotations_index_loc, impl->m_has_password, impl->m_password, ann_idx_xml, a_enc))
			{
				XmlDocGuard ann_doc(parseXmlBuffer(ann_idx_xml, mode, impl->m_manage_xml_parser));
				if (ann_doc.doc)
				{
					xmlNodePtr aroot = xmlDocGetRootElement(ann_doc.doc);
					std::string ann_dir = dirOfZipPath(annotations_index_loc);
					for (xmlNodePtr ap = aroot ? aroot->children : NULL; ap != NULL; ap = ap->next)
					{
						if (ap->type != XML_ELEMENT_NODE || xmlLocalName(ap) != "Page")
							continue;
						std::string pid = xmlAttrValue(ap, "PageID");
						for (xmlNodePtr fl = ap->children; fl != NULL; fl = fl->next)
						{
							if (fl->type == XML_ELEMENT_NODE && xmlLocalName(fl) == "FileLoc")
							{
								std::string aloc = resolveZipPath(ann_dir, trimAscii(xmlNodeText(fl)));
								if (!aloc.empty())
									page_annots[pid].push_back(aloc);
							}
						}
					}
				}
			}
			else if (a_enc)
			{
				impl->m_encrypted = true;
			}
		}

		// Parse each page in document page order
		for (size_t pi = 0; pi < pages.size(); ++pi)
		{
			const std::string& pid = pages[pi].first;
			const std::string& page_path = pages[pi].second;
			std::string page_xml;
			bool p_enc = false;
			if (!readZipEntryAuto(zipfile, page_path, impl->m_has_password, impl->m_password, page_xml, p_enc))
			{
				if (p_enc)
				{
					impl->m_encrypted = true;
					impl->m_error = true;
					zipfile.close();
					return "";
				}
				continue;
			}

			XmlDocGuard page_dom(parseXmlBuffer(page_xml, mode, impl->m_manage_xml_parser));
			if (!page_dom.doc)
				continue;
			xmlNodePtr proot = xmlDocGetRootElement(page_dom.doc);
			if (!proot)
				continue;

			// Load optional PageRes referenced directly by this page
			std::string page_dir = dirOfZipPath(page_path);
			std::vector<std::string> page_tpl_ids;
			for (xmlNodePtr pch = proot->children; pch != NULL; pch = pch->next)
			{
				if (pch->type != XML_ELEMENT_NODE)
					continue;
				std::string pn = xmlLocalName(pch);
				if (pn == "PageRes")
				{
					loadResourceXml(zipfile, resolveZipPath(page_dir, trimAscii(xmlNodeText(pch))), mode,
					                impl->m_manage_xml_parser, impl->m_has_password, impl->m_password,
					                res_maps, impl->m_encrypted);
				}
				else if (pn == "Template")
				{
					std::string tid = xmlAttrValue(pch, "TemplateID");
					if (!tid.empty())
						page_tpl_ids.push_back(tid);
				}
			}

			std::vector<TextFragment> frags;
			size_t seq = 0;
			std::set<std::string> seen_imgs;

			// Render referenced template pages into the same page fragment pool
			for (size_t ti = 0; ti < page_tpl_ids.size(); ++ti)
			{
				std::map<std::string, std::string>::const_iterator it = template_pages.find(page_tpl_ids[ti]);
				if (it == template_pages.end())
					continue;
				std::string txml;
				bool t_enc = false;
				if (readZipEntryAuto(zipfile, it->second, impl->m_has_password, impl->m_password, txml, t_enc))
				{
					XmlDocGuard tdoc(parseXmlBuffer(txml, mode, impl->m_manage_xml_parser));
					xmlNodePtr troot = tdoc.doc ? xmlDocGetRootElement(tdoc.doc) : NULL;
					if (troot)
					{
						for (xmlNodePtr tc = troot->children; tc != NULL; tc = tc->next)
						{
							if (tc->type == XML_ELEMENT_NODE && xmlLocalName(tc) == "Content")
								impl->extractPageItems(tc, zipfile, res_maps, formatting, Matrix2D(), frags, impl->m_links, seq, seen_imgs, impl->m_encrypted);
						}
					}
				}
				else if (t_enc)
				{
					impl->m_encrypted = true;
				}
			}

			for (xmlNodePtr pch = proot->children; pch != NULL; pch = pch->next)
			{
				if (pch->type == XML_ELEMENT_NODE && xmlLocalName(pch) == "Content")
				{
					impl->extractPageItems(pch, zipfile, res_maps, formatting, Matrix2D(), frags, impl->m_links, seq, seen_imgs, impl->m_encrypted);
				}
				else if (pch->type == XML_ELEMENT_NODE && xmlLocalName(pch) == "Actions")
				{
					impl->extractActionsLinks(pch, impl->m_links);
				}
			}

			std::string page_text = formatOfdLayoutLines(frags, formatting);
			if (!page_text.empty())
			{
				if (!total_text.empty())
					total_text += '\n';
				total_text += page_text;
			}

			// Extract annotations anchored to this page
			std::map<std::string, std::vector<std::string> >::const_iterator ait = page_annots.find(pid);
			if (ait != page_annots.end())
			{
				for (size_t ai = 0; ai < ait->second.size(); ++ai)
				{
					impl->processPageAnnotations(zipfile, ait->second[ai], res_maps, mode, formatting, extra_annots, impl->m_links, impl->m_encrypted);
				}
			}
		}

		// Extract Outlines, Bookmarks, CustomTags, Extensions, Attachments
		if (!doc_outlines_text.empty())
			appendParagraphBlock(extra_aux, doc_outlines_text);
		if (!doc_bookmarks_text.empty())
			appendParagraphBlock(extra_aux, doc_bookmarks_text);

		if (!custom_tags_loc.empty())
		{
			std::string cxml;
			bool c_enc = false;
			if (readZipEntryAuto(zipfile, custom_tags_loc, impl->m_has_password, impl->m_password, cxml, c_enc))
			{
				XmlDocGuard cdoc(parseXmlBuffer(cxml, mode, impl->m_manage_xml_parser));
				xmlNodePtr croot = cdoc.doc ? xmlDocGetRootElement(cdoc.doc) : NULL;
				std::string cdir = dirOfZipPath(custom_tags_loc);
				for (xmlNodePtr ct = croot ? croot->children : NULL; ct != NULL; ct = ct->next)
				{
					if (ct->type != XML_ELEMENT_NODE || xmlLocalName(ct) != "CustomTag")
						continue;
					for (xmlNodePtr sub = ct->children; sub != NULL; sub = sub->next)
					{
						if (sub->type == XML_ELEMENT_NODE && xmlLocalName(sub) == "FileLoc")
						{
							std::string tloc = resolveZipPath(cdir, trimAscii(xmlNodeText(sub)));
							std::string txml;
							bool te = false;
							if (readZipEntryAuto(zipfile, tloc, impl->m_has_password, impl->m_password, txml, te))
							{
								XmlDocGuard tdoc(parseXmlBuffer(txml, mode, impl->m_manage_xml_parser));
								if (tdoc.doc)
									impl->collectGenericXmlLeafText(xmlDocGetRootElement(tdoc.doc), extra_aux);
							}
							else if (te)
							{
								impl->m_encrypted = true;
							}
						}
					}
				}
			}
			else if (c_enc)
			{
				impl->m_encrypted = true;
			}
		}

		if (!extensions_loc.empty())
		{
			std::string exml;
			bool e_enc = false;
			if (readZipEntryAuto(zipfile, extensions_loc, impl->m_has_password, impl->m_password, exml, e_enc))
			{
				XmlDocGuard edoc(parseXmlBuffer(exml, mode, impl->m_manage_xml_parser));
				if (edoc.doc)
					impl->collectGenericXmlLeafText(xmlDocGetRootElement(edoc.doc), extra_aux);
			}
			else if (e_enc)
			{
				impl->m_encrypted = true;
			}
		}

		if (!attachments_loc.empty())
		{
			impl->processAttachments(zipfile, attachments_loc, mode, formatting, extra_aux, impl->m_encrypted);
		}
	}

	zipfile.close();

	if (impl->m_encrypted)
	{
		impl->m_error = true;
		return "";
	}

	if (!extra_annots.empty())
		total_text += extra_annots;
	if (!extra_aux.empty())
		appendParagraphBlock(total_text, extra_aux);

	return total_text;
}

Metadata OFDParser::metaData()
{
	Metadata meta;
	impl->m_error = false;
	impl->m_encrypted = false;

	DocToTextUnzip zipfile;
	if (!openZip(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
	{
		impl->m_error = true;
		return meta;
	}

	std::string ofd_xml;
	bool enc = false;
	if (!readZipEntryAuto(zipfile, "OFD.xml", impl->m_has_password, impl->m_password, ofd_xml, enc))
	{
		impl->m_encrypted = enc;
		impl->m_error = true;
		zipfile.close();
		return meta;
	}

	XmlDocGuard ofd_doc(parseXmlBuffer(ofd_xml, PARSE_XML, impl->m_manage_xml_parser));
	if (!ofd_doc.doc)
	{
		impl->m_error = true;
		zipfile.close();
		return meta;
	}

	xmlNodePtr root = xmlDocGetRootElement(ofd_doc.doc);
	int total_pages = 0;

	for (xmlNodePtr body = root ? root->children : NULL; body != NULL; body = body->next)
	{
		if (body->type != XML_ELEMENT_NODE || xmlLocalName(body) != "DocBody")
			continue;
		for (xmlNodePtr ch = body->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string cname = xmlLocalName(ch);
			if (cname == "DocInfo")
			{
				for (xmlNodePtr info = ch->children; info != NULL; info = info->next)
				{
					if (info->type != XML_ELEMENT_NODE)
						continue;
					std::string iname = xmlLocalName(info);
					std::string val = trimAscii(xmlNodeText(info));
					if (iname == "Author" && !val.empty())
					{
						meta.setAuthorType(Metadata::EXTRACTED);
						meta.setAuthor(val);
					}
					else if (iname == "CreationDate" && !val.empty())
					{
						tm d;
						if (parseFlexibleIsoDate(val, d))
						{
							meta.setCreationDateType(Metadata::EXTRACTED);
							meta.setCreationDate(d);
						}
					}
					else if (iname == "ModDate" && !val.empty())
					{
						tm d;
						if (parseFlexibleIsoDate(val, d))
						{
							meta.setLastModificationDateType(Metadata::EXTRACTED);
							meta.setLastModificationDate(d);
						}
					}
					else if (iname == "CustomDatas")
					{
						for (xmlNodePtr cd = info->children; cd != NULL; cd = cd->next)
						{
							if (cd->type == XML_ELEMENT_NODE && xmlLocalName(cd) == "CustomData")
							{
								std::string k = xmlAttrValue(cd, "Name");
								std::string v = trimAscii(xmlNodeText(cd));
								if (!k.empty() && !v.empty())
									meta.addField(k, Variant(v));
							}
						}
					}
					else if (!val.empty() &&
					         (iname == "Title" || iname == "Subject" || iname == "Abstract" ||
					          iname == "DocUsage" || iname == "Creator" || iname == "CreatorVersion" || iname == "DocID"))
					{
						meta.addField(iname, Variant(val));
					}
				}
			}
			else if (cname == "DocRoot")
			{
				std::string doc_loc = resolveZipPath("", trimAscii(xmlNodeText(ch)));
				std::string dxml;
				bool d_enc = false;
				if (readZipEntryAuto(zipfile, doc_loc, impl->m_has_password, impl->m_password, dxml, d_enc))
				{
					XmlDocGuard ddoc(parseXmlBuffer(dxml, PARSE_XML, impl->m_manage_xml_parser));
					xmlNodePtr droot = ddoc.doc ? xmlDocGetRootElement(ddoc.doc) : NULL;
					for (xmlNodePtr sec = droot ? droot->children : NULL; sec != NULL; sec = sec->next)
					{
						if (sec->type == XML_ELEMENT_NODE && xmlLocalName(sec) == "Pages")
						{
							for (xmlNodePtr p = sec->children; p != NULL; p = p->next)
							{
								if (p->type == XML_ELEMENT_NODE && xmlLocalName(p) == "Page")
									++total_pages;
							}
						}
					}
				}
			}
		}
	}

	if (total_pages > 0)
	{
		meta.setPageCountType(Metadata::EXTRACTED);
		meta.setPageCount(total_pages);
	}
	zipfile.close();
	return meta;
}

bool OFDParser::error()
{
	return impl->m_error;
}

bool OFDParser::encrypted()
{
	return impl->m_encrypted;
}
