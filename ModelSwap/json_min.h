#pragma once

// Self-contained RFC-8259 JSON parser with .recx extensions:
//   - UTF-8 BOM stripping
//   - // line comments and /* */ block comments (unterminated block comment refused)
//   - Single trailing comma before ']' or '}'
//   - Lone UTF-16 surrogate escapes refused ('bad-escape')
//   - Duplicate object keys (ASCII case-free): first wins, later spellings recorded in dupKeys
//   - File-level .recx prechecks: 1 MiB cap ('too-large'), 'empty', 'not-object', 'binary'
// Avoids external dependencies so X01TeslaScripts builds offline with CommonLibF4 only.

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace json_min
{
	inline std::string FoldASCII(std::string_view a_sv)
	{
		std::string out;
		out.reserve(a_sv.size());
		for (unsigned char c : a_sv) {
			if (c >= 'A' && c <= 'Z') {
				out.push_back(static_cast<char>(c - 'A' + 'a'));
			} else {
				out.push_back(static_cast<char>(c));
			}
		}
		return out;
	}

	inline bool EqualFoldASCII(std::string_view a_l, std::string_view a_r) noexcept
	{
		if (a_l.size() != a_r.size()) {
			return false;
		}
		for (std::size_t i = 0; i < a_l.size(); ++i) {
			unsigned char cl = static_cast<unsigned char>(a_l[i]);
			unsigned char cr = static_cast<unsigned char>(a_r[i]);
			if (cl >= 'A' && cl <= 'Z') {
				cl = static_cast<unsigned char>(cl - 'A' + 'a');
			}
			if (cr >= 'A' && cr <= 'Z') {
				cr = static_cast<unsigned char>(cr - 'A' + 'a');
			}
			if (cl != cr) {
				return false;
			}
		}
		return true;
	}

	struct Value
	{
		using Array = std::vector<Value>;
		struct Object
		{
			std::vector<std::pair<std::string, Value>> members;
			std::vector<std::string>                   dupKeys;

			[[nodiscard]] const Value* FindCI(std::string_view a_key) const noexcept
			{
				for (const auto& [k, v] : members) {
					if (EqualFoldASCII(k, a_key)) {
						return &v;
					}
				}
				return nullptr;
			}

			[[nodiscard]] Value* FindMutCI(std::string_view a_key) noexcept
			{
				for (auto& [k, v] : members) {
					if (EqualFoldASCII(k, a_key)) {
						return &v;
					}
				}
				return nullptr;
			}

			[[nodiscard]] const std::pair<std::string, Value>* FindEntryCI(std::string_view a_key) const noexcept
			{
				for (const auto& kv : members) {
					if (EqualFoldASCII(kv.first, a_key)) {
						return &kv;
					}
				}
				return nullptr;
			}

			void SetOrReplaceCI(std::string a_key, Value a_val)
			{
				for (auto& [k, v] : members) {
					if (EqualFoldASCII(k, a_key)) {
						k = std::move(a_key);
						v = std::move(a_val);
						return;
					}
				}
				members.emplace_back(std::move(a_key), std::move(a_val));
			}
		};

		using Storage = std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object>;

		Storage data{ nullptr };

		[[nodiscard]] bool IsNull() const noexcept { return std::holds_alternative<std::nullptr_t>(data); }
		[[nodiscard]] bool IsBool() const noexcept { return std::holds_alternative<bool>(data); }
		[[nodiscard]] bool IsInt() const noexcept { return std::holds_alternative<std::int64_t>(data); }
		[[nodiscard]] bool IsNumber() const noexcept
		{
			return std::holds_alternative<std::int64_t>(data) || std::holds_alternative<double>(data);
		}
		[[nodiscard]] bool IsString() const noexcept { return std::holds_alternative<std::string>(data); }
		[[nodiscard]] bool IsArray() const noexcept { return std::holds_alternative<Array>(data); }
		[[nodiscard]] bool IsObject() const noexcept { return std::holds_alternative<Object>(data); }

		[[nodiscard]] bool AsBool(bool a_default = false) const noexcept
		{
			return IsBool() ? std::get<bool>(data) : a_default;
		}
		[[nodiscard]] std::int64_t AsInt(std::int64_t a_default = 0) const noexcept
		{
			if (IsInt()) {
				return std::get<std::int64_t>(data);
			}
			if (std::holds_alternative<double>(data)) {
				return static_cast<std::int64_t>(std::get<double>(data));
			}
			return a_default;
		}
		[[nodiscard]] const std::string& AsString() const { return std::get<std::string>(data); }
		[[nodiscard]] const Array&       AsArray() const { return std::get<Array>(data); }
		[[nodiscard]] const Object&      AsObject() const { return std::get<Object>(data); }
		[[nodiscard]] Object&            AsObjectMut() { return std::get<Object>(data); }

		[[nodiscard]] const Value* FindCI(std::string_view a_key) const noexcept
		{
			return IsObject() ? std::get<Object>(data).FindCI(a_key) : nullptr;
		}

		[[nodiscard]] const std::pair<std::string, Value>* FindEntryCI(std::string_view a_key) const noexcept
		{
			return IsObject() ? std::get<Object>(data).FindEntryCI(a_key) : nullptr;
		}
	};

	inline bool IsValidUTF8(std::string_view a_bytes) noexcept
	{
		std::size_t i = 0;
		const auto  n = a_bytes.size();
		while (i < n) {
			const unsigned char b0 = static_cast<unsigned char>(a_bytes[i]);
			if (b0 <= 0x7F) {
				++i;
			} else if (b0 >= 0xC2 && b0 <= 0xDF) {
				if (i + 1 >= n || (static_cast<unsigned char>(a_bytes[i + 1]) & 0xC0) != 0x80) {
					return false;
				}
				i += 2;
			} else if (b0 >= 0xE0 && b0 <= 0xEF) {
				if (i + 2 >= n) {
					return false;
				}
				const unsigned char b1 = static_cast<unsigned char>(a_bytes[i + 1]);
				const unsigned char b2 = static_cast<unsigned char>(a_bytes[i + 2]);
				if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
					return false;
				}
				if (b0 == 0xE0 && b1 < 0xA0) {
					return false;
				}
				if (b0 == 0xED && b1 >= 0xA0) {
					return false;  // UTF-16 surrogate code points invalid in UTF-8
				}
				i += 3;
			} else if (b0 >= 0xF0 && b0 <= 0xF4) {
				if (i + 3 >= n) {
					return false;
				}
				const unsigned char b1 = static_cast<unsigned char>(a_bytes[i + 1]);
				const unsigned char b2 = static_cast<unsigned char>(a_bytes[i + 2]);
				const unsigned char b3 = static_cast<unsigned char>(a_bytes[i + 3]);
				if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) {
					return false;
				}
				if (b0 == 0xF0 && b1 < 0x90) {
					return false;
				}
				if (b0 == 0xF4 && b1 >= 0x90) {
					return false;
				}
				i += 4;
			} else {
				return false;
			}
		}
		return true;
	}

	class Parser
	{
	public:
		explicit Parser(std::string_view a_src) noexcept :
			src_(a_src)
		{}

		bool Parse(Value& a_out, std::string& a_refusalWord, std::string& a_err)
		{
			// Strip UTF-8 BOM if present
			if (src_.size() >= 3 &&
				static_cast<unsigned char>(src_[0]) == 0xEF &&
				static_cast<unsigned char>(src_[1]) == 0xBB &&
				static_cast<unsigned char>(src_[2]) == 0xBF) {
				pos_ = 3;
			}
			if (!SkipWS()) {
				a_refusalWord = refusal_.empty() ? "malformed" : refusal_;
				a_err = err_;
				return false;
			}
			if (pos_ >= src_.size()) {
				a_refusalWord = "empty";
				a_err = "empty file";
				return false;
			}
			const char first = Peek();
			if (first == '[') {
				a_refusalWord = "not-object";
				a_err = "top-level bare list is refused in .recx";
				return false;
			}
			if (first != '{') {
				a_refusalWord = "binary";
				a_err = "first byte is not '{' (not the JSON generation)";
				return false;
			}
			if (!IsValidUTF8(src_.substr(pos_))) {
				a_refusalWord = "malformed";
				a_err = "invalid UTF-8 byte sequence";
				return false;
			}
			if (!ParseValue(a_out, 0)) {
				a_refusalWord = refusal_.empty() ? "malformed" : refusal_;
				a_err = err_;
				return false;
			}
			if (!SkipWS()) {
				a_refusalWord = refusal_.empty() ? "malformed" : refusal_;
				a_err = err_;
				return false;
			}
			if (pos_ != src_.size()) {
				SetErr("unexpected trailing tokens after root JSON object");
				a_refusalWord = "malformed";
				a_err = err_;
				return false;
			}
			return true;
		}

	private:
		static constexpr int kMaxDepth = 64;

		void SetErr(std::string_view a_msg, std::string_view a_refusal = "malformed")
		{
			if (err_.empty()) {
				err_ = "line " + std::to_string(line_) + ", col " + std::to_string(col_) + ": " + std::string(a_msg);
				refusal_ = std::string(a_refusal);
			}
		}

		char Peek() const noexcept { return pos_ < src_.size() ? src_[pos_] : '\0'; }

		char Get() noexcept
		{
			if (pos_ >= src_.size()) {
				return '\0';
			}
			const char c = src_[pos_++];
			if (c == '\n') {
				++line_;
				col_ = 1;
			} else {
				++col_;
			}
			return c;
		}

		bool SkipWS()
		{
			while (pos_ < src_.size()) {
				const char c = src_[pos_];
				if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
					Get();
					continue;
				}
				if (c == '/' && pos_ + 1 < src_.size()) {
					if (src_[pos_ + 1] == '/') {
						Get();
						Get();
						while (pos_ < src_.size() && Peek() != '\n') {
							Get();
						}
						continue;
					}
					if (src_[pos_ + 1] == '*') {
						Get();
						Get();
						bool closed = false;
						while (pos_ + 1 < src_.size()) {
							if (src_[pos_] == '*' && src_[pos_ + 1] == '/') {
								Get();
								Get();
								closed = true;
								break;
							}
							Get();
						}
						if (!closed) {
							SetErr("unterminated /* block comment");
							return false;
						}
						continue;
					}
				}
				break;
			}
			return true;
		}

		bool ParseValue(Value& a_out, int a_depth)
		{
			if (a_depth > kMaxDepth) {
				SetErr("JSON nesting depth exceeded");
				return false;
			}
			if (!SkipWS()) {
				return false;
			}
			if (pos_ >= src_.size()) {
				SetErr("unexpected end of input");
				return false;
			}
			const char c = Peek();
			if (c == '{') {
				return ParseObject(a_out, a_depth + 1);
			}
			if (c == '[') {
				return ParseArray(a_out, a_depth + 1);
			}
			if (c == '"') {
				std::string s;
				if (!ParseString(s)) {
					return false;
				}
				a_out.data = std::move(s);
				return true;
			}
			if (c == 't') {
				return ConsumeLiteral("true", a_out, true);
			}
			if (c == 'f') {
				return ConsumeLiteral("false", a_out, false);
			}
			if (c == 'n') {
				return ConsumeLiteral("null", a_out, nullptr);
			}
			if (c == '-' || (c >= '0' && c <= '9')) {
				return ParseNumber(a_out);
			}
			SetErr("unexpected character while parsing JSON value");
			return false;
		}

		template <class T>
		bool ConsumeLiteral(std::string_view a_lit, Value& a_out, T a_val)
		{
			if (src_.substr(pos_, a_lit.size()) != a_lit) {
				SetErr("invalid literal");
				return false;
			}
			for (std::size_t i = 0; i < a_lit.size(); ++i) {
				Get();
			}
			a_out.data = a_val;
			return true;
		}

		bool ParseObject(Value& a_out, int a_depth)
		{
			Get();  // '{'
			Value::Object obj;
			if (!SkipWS()) {
				return false;
			}
			if (Peek() == '}') {
				Get();
				a_out.data = std::move(obj);
				return true;
			}
			while (true) {
				if (!SkipWS()) {
					return false;
				}
				if (Peek() != '"') {
					SetErr("expected string key in object");
					return false;
				}
				std::string key;
				if (!ParseString(key)) {
					return false;
				}
				if (!SkipWS()) {
					return false;
				}
				if (Peek() != ':') {
					SetErr("expected ':' after object key");
					return false;
				}
				Get();
				Value val;
				if (!ParseValue(val, a_depth)) {
					return false;
				}
				// .recx rule 7: duplicate keys (ASCII case-free) -> first wins, warn duplicate
				if (obj.FindCI(key) != nullptr) {
					obj.dupKeys.push_back(std::move(key));
				} else {
					obj.members.emplace_back(std::move(key), std::move(val));
				}
				if (!SkipWS()) {
					return false;
				}
				const char sep = Peek();
				if (sep == ',') {
					Get();
					if (!SkipWS()) {
						return false;
					}
					// .recx rule 4: allow one trailing comma before '}'
					if (Peek() == '}') {
						Get();
						a_out.data = std::move(obj);
						return true;
					}
					continue;
				}
				if (sep == '}') {
					Get();
					a_out.data = std::move(obj);
					return true;
				}
				SetErr("expected ',' or '}' in object");
				return false;
			}
		}

		bool ParseArray(Value& a_out, int a_depth)
		{
			Get();  // '['
			Value::Array arr;
			if (!SkipWS()) {
				return false;
			}
			if (Peek() == ']') {
				Get();
				a_out.data = std::move(arr);
				return true;
			}
			while (true) {
				Value val;
				if (!ParseValue(val, a_depth)) {
					return false;
				}
				arr.push_back(std::move(val));
				if (!SkipWS()) {
					return false;
				}
				const char sep = Peek();
				if (sep == ',') {
					Get();
					if (!SkipWS()) {
						return false;
					}
					// .recx rule 4: allow one trailing comma before ']'
					if (Peek() == ']') {
						Get();
						a_out.data = std::move(arr);
						return true;
					}
					continue;
				}
				if (sep == ']') {
					Get();
					a_out.data = std::move(arr);
					return true;
				}
				SetErr("expected ',' or ']' in array");
				return false;
			}
		}

		static bool ParseHex4(std::string_view a_hex, std::uint32_t& a_out) noexcept
		{
			if (a_hex.size() != 4) {
				return false;
			}
			std::uint32_t v = 0;
			for (char c : a_hex) {
				v <<= 4;
				if (c >= '0' && c <= '9') {
					v |= static_cast<std::uint32_t>(c - '0');
				} else if (c >= 'a' && c <= 'f') {
					v |= static_cast<std::uint32_t>(c - 'a' + 10);
				} else if (c >= 'A' && c <= 'F') {
					v |= static_cast<std::uint32_t>(c - 'A' + 10);
				} else {
					return false;
				}
			}
			a_out = v;
			return true;
		}

		static void AppendUTF8(std::string& a_out, std::uint32_t a_cp)
		{
			if (a_cp <= 0x7F) {
				a_out.push_back(static_cast<char>(a_cp));
			} else if (a_cp <= 0x7FF) {
				a_out.push_back(static_cast<char>(0xC0 | ((a_cp >> 6) & 0x1F)));
				a_out.push_back(static_cast<char>(0x80 | (a_cp & 0x3F)));
			} else if (a_cp <= 0xFFFF) {
				a_out.push_back(static_cast<char>(0xE0 | ((a_cp >> 12) & 0x0F)));
				a_out.push_back(static_cast<char>(0x80 | ((a_cp >> 6) & 0x3F)));
				a_out.push_back(static_cast<char>(0x80 | (a_cp & 0x3F)));
			} else {
				a_out.push_back(static_cast<char>(0xF0 | ((a_cp >> 18) & 0x07)));
				a_out.push_back(static_cast<char>(0x80 | ((a_cp >> 12) & 0x3F)));
				a_out.push_back(static_cast<char>(0x80 | ((a_cp >> 6) & 0x3F)));
				a_out.push_back(static_cast<char>(0x80 | (a_cp & 0x3F)));
			}
		}

		bool ParseString(std::string& a_out)
		{
			Get();  // '"'
			a_out.clear();
			while (pos_ < src_.size()) {
				const char c = Get();
				if (c == '"') {
					return true;
				}
				if (static_cast<unsigned char>(c) < 0x20) {
					SetErr("unescaped control character in string");
					return false;
				}
				if (c != '\\') {
					a_out.push_back(c);
					continue;
				}
				if (pos_ >= src_.size()) {
					SetErr("unterminated escape sequence in string");
					return false;
				}
				const char e = Get();
				switch (e) {
				case '"': a_out.push_back('"'); break;
				case '\\': a_out.push_back('\\'); break;
				case '/': a_out.push_back('/'); break;
				case 'b': a_out.push_back('\b'); break;
				case 'f': a_out.push_back('\f'); break;
				case 'n': a_out.push_back('\n'); break;
				case 'r': a_out.push_back('\r'); break;
				case 't': a_out.push_back('\t'); break;
				case 'u': {
					if (pos_ + 4 > src_.size()) {
						SetErr("truncated \\uXXXX escape");
						return false;
					}
					std::uint32_t cp = 0;
					if (!ParseHex4(src_.substr(pos_, 4), cp)) {
						SetErr("invalid \\uXXXX hex digits");
						return false;
					}
					for (int i = 0; i < 4; ++i) {
						Get();
					}
					if (cp >= 0xD800 && cp <= 0xDBFF) {
						if (pos_ + 6 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
							std::uint32_t low = 0;
							if (ParseHex4(src_.substr(pos_ + 2, 4), low) && low >= 0xDC00 && low <= 0xDFFF) {
								for (int i = 0; i < 6; ++i) {
									Get();
								}
								cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
							} else {
								SetErr("lone high UTF-16 surrogate escape", "bad-escape");
								return false;
							}
						} else {
							SetErr("lone high UTF-16 surrogate escape", "bad-escape");
							return false;
						}
					} else if (cp >= 0xDC00 && cp <= 0xDFFF) {
						SetErr("lone low UTF-16 surrogate escape", "bad-escape");
						return false;
					}
					AppendUTF8(a_out, cp);
					break;
				}
				default:
					SetErr("invalid escape sequence in string");
					return false;
				}
			}
			SetErr("unterminated string");
			return false;
		}

		bool ParseNumber(Value& a_out)
		{
			const std::size_t start = pos_;
			bool              isFloat = false;
			if (Peek() == '-') {
				Get();
			}
			if (Peek() == '0') {
				Get();
				if (Peek() >= '0' && Peek() <= '9') {
					SetErr("leading zero in number");
					return false;
				}
			} else if (Peek() >= '1' && Peek() <= '9') {
				while (Peek() >= '0' && Peek() <= '9') {
					Get();
				}
			} else {
				SetErr("invalid number");
				return false;
			}
			if (Peek() == '.') {
				isFloat = true;
				Get();
				if (!(Peek() >= '0' && Peek() <= '9')) {
					SetErr("expected digit after decimal point");
					return false;
				}
				while (Peek() >= '0' && Peek() <= '9') {
					Get();
				}
			}
			if (Peek() == 'e' || Peek() == 'E') {
				isFloat = true;
				Get();
				if (Peek() == '+' || Peek() == '-') {
					Get();
				}
				if (!(Peek() >= '0' && Peek() <= '9')) {
					SetErr("expected digit in exponent");
					return false;
				}
				while (Peek() >= '0' && Peek() <= '9') {
					Get();
				}
			}
			const auto sv = src_.substr(start, pos_ - start);
			if (!isFloat) {
				std::int64_t iv = 0;
				const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), iv);
				if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
					a_out.data = iv;
					return true;
				}
			}
			double dv = 0.0;
			const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), dv);
			if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
				SetErr("number out of range");
				return false;
			}
			a_out.data = dv;
			return true;
		}

		std::string_view src_;
		std::size_t      pos_{ 0 };
		std::size_t      line_{ 1 };
		std::size_t      col_{ 1 };
		std::string      err_;
		std::string      refusal_;
	};

	inline bool ReadRecxFile(
		const std::filesystem::path& a_path,
		Value&                       a_out,
		std::string&                 a_refusalWord,
		std::string&                 a_err)
	{
		constexpr std::uintmax_t kMaxBytes = 1048576;  // .recx rule 1: 1 MiB cap
		std::error_code          ec;
		const auto               sz = std::filesystem::file_size(a_path, ec);
		if (!ec && sz > kMaxBytes) {
			a_refusalWord = "too-large";
			a_err = "file exceeds 1 MiB limit";
			return false;
		}
		std::ifstream ifs(a_path, std::ios::binary);
		if (!ifs) {
			a_refusalWord = "io-error";
			a_err = "failed to open file";
			return false;
		}
		std::ostringstream ss;
		ss << ifs.rdbuf();
		const std::string content = ss.str();
		if (content.size() > kMaxBytes) {
			a_refusalWord = "too-large";
			a_err = "file exceeds 1 MiB limit";
			return false;
		}
		Parser parser(content);
		return parser.Parse(a_out, a_refusalWord, a_err);
	}
}
