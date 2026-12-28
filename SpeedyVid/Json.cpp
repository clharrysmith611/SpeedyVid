#include "framework.h"
#include "Json.h"

#include <charconv>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>

JsonValue JsonValue::MakeBool(bool value)
{
	JsonValue v;
	v.m_type = Type::Bool;
	v.m_bool = value;
	return v;
}

JsonValue JsonValue::MakeNumber(double value)
{
	JsonValue v;
	v.m_type = Type::Number;
	v.m_number = std::isfinite(value) ? value : 0.0;
	return v;
}

JsonValue JsonValue::MakeString(std::wstring value)
{
	JsonValue v;
	v.m_type = Type::String;
	v.m_string = std::move(value);
	return v;
}

JsonValue JsonValue::MakeArray()
{
	JsonValue v;
	v.m_type = Type::Array;
	return v;
}

JsonValue JsonValue::MakeObject()
{
	JsonValue v;
	v.m_type = Type::Object;
	return v;
}

bool JsonValue::AsBool(bool fallback) const
{
	return m_type == Type::Bool ? m_bool : fallback;
}

double JsonValue::AsNumber(double fallback) const
{
	return m_type == Type::Number ? m_number : fallback;
}

std::wstring JsonValue::AsString(const std::wstring& fallback) const
{
	return m_type == Type::String ? m_string : fallback;
}

const JsonValue* JsonValue::Find(const std::wstring& key) const
{
	if (m_type != Type::Object)
	{
		return nullptr;
	}
	for (size_t i = 0; i < m_keys.size(); ++i)
	{
		if (m_keys[i] == key)
		{
			return &m_items[i];
		}
	}
	return nullptr;
}

void JsonValue::Set(const std::wstring& key, JsonValue value)
{
	if (m_type != Type::Object)
	{
		return;
	}
	for (size_t i = 0; i < m_keys.size(); ++i)
	{
		if (m_keys[i] == key)
		{
			m_items[i] = std::move(value);
			return;
		}
	}
	m_keys.push_back(key);
	m_items.push_back(std::move(value));
}

void JsonValue::Append(JsonValue value)
{
	if (m_type == Type::Array)
	{
		m_items.push_back(std::move(value));
	}
}

namespace
{
	constexpr int kMaxDepth = 64;

	bool Utf8ToWide(const std::string& utf8, std::wstring& wide)
	{
		wide.clear();
		if (utf8.empty())
		{
			return true;
		}
		if (utf8.size() > static_cast<size_t>(INT_MAX))
		{
			return false;
		}
		const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
											   static_cast<int>(utf8.size()), nullptr, 0);
		if (length <= 0)
		{
			return false;
		}
		wide.resize(static_cast<size_t>(length));
		return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
								   wide.data(), length) == length;
	}

	bool WideToUtf8(const std::wstring& wide, std::string& utf8)
	{
		utf8.clear();
		if (wide.empty())
		{
			return true;
		}
		if (wide.size() > static_cast<size_t>(INT_MAX))
		{
			return false;
		}
		const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
											   nullptr, nullptr);
		if (length <= 0)
		{
			return false;
		}
		utf8.resize(static_cast<size_t>(length));
		return WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length,
								   nullptr, nullptr) == length;
	}

	void AppendUtf8(std::string& out, unsigned long cp)
	{
		if (cp < 0x80)
		{
			out.push_back(static_cast<char>(cp));
		}
		else if (cp < 0x800)
		{
			out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
		else if (cp < 0x10000)
		{
			out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
		else
		{
			out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
	}

	class Parser
	{
	public:
		explicit Parser(const std::string& text) : m_text(text) {}

		bool Parse(JsonValue& result, std::wstring& error)
		{
			// Skip a UTF-8 byte order mark if an editor added one.
			if (m_text.size() >= 3 && static_cast<unsigned char>(m_text[0]) == 0xEF &&
				static_cast<unsigned char>(m_text[1]) == 0xBB && static_cast<unsigned char>(m_text[2]) == 0xBF)
			{
				m_pos = 3;
			}
			if (!ParseValue(result, 0))
			{
				error = m_error + L" at offset " + std::to_wstring(m_pos);
				return false;
			}
			SkipWhitespace();
			if (m_pos != m_text.size())
			{
				error = L"Unexpected trailing data at offset " + std::to_wstring(m_pos);
				return false;
			}
			return true;
		}

	private:
		bool Fail(const wchar_t* message)
		{
			if (m_error.empty())
			{
				m_error = message;
			}
			return false;
		}

		void SkipWhitespace()
		{
			while (m_pos < m_text.size())
			{
				const char c = m_text[m_pos];
				if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
				{
					break;
				}
				++m_pos;
			}
		}

		bool Match(const char* literal)
		{
			const size_t length = strlen(literal);
			if (m_text.compare(m_pos, length, literal) == 0)
			{
				m_pos += length;
				return true;
			}
			return false;
		}

		bool ParseValue(JsonValue& out, int depth)
		{
			if (depth > kMaxDepth)
			{
				return Fail(L"Nesting too deep");
			}
			SkipWhitespace();
			if (m_pos >= m_text.size())
			{
				return Fail(L"Unexpected end of data");
			}
			const char c = m_text[m_pos];
			if (c == '{')
			{
				return ParseObject(out, depth);
			}
			if (c == '[')
			{
				return ParseArray(out, depth);
			}
			if (c == '"')
			{
				std::wstring s;
				if (!ParseString(s))
				{
					return false;
				}
				out = JsonValue::MakeString(std::move(s));
				return true;
			}
			if (Match("true"))
			{
				out = JsonValue::MakeBool(true);
				return true;
			}
			if (Match("false"))
			{
				out = JsonValue::MakeBool(false);
				return true;
			}
			if (Match("null"))
			{
				out = JsonValue();
				return true;
			}
			if (c == '-' || (c >= '0' && c <= '9'))
			{
				return ParseNumber(out);
			}
			return Fail(L"Unexpected character");
		}

		bool ParseObject(JsonValue& out, int depth)
		{
			out = JsonValue::MakeObject();
			++m_pos; // '{'
			SkipWhitespace();
			if (m_pos < m_text.size() && m_text[m_pos] == '}')
			{
				++m_pos;
				return true;
			}
			for (;;)
			{
				SkipWhitespace();
				if (m_pos >= m_text.size() || m_text[m_pos] != '"')
				{
					return Fail(L"Expected object key");
				}
				std::wstring key;
				if (!ParseString(key))
				{
					return false;
				}
				SkipWhitespace();
				if (m_pos >= m_text.size() || m_text[m_pos] != ':')
				{
					return Fail(L"Expected ':'");
				}
				++m_pos;
				JsonValue value;
				if (!ParseValue(value, depth + 1))
				{
					return false;
				}
				out.Set(key, std::move(value));
				SkipWhitespace();
				if (m_pos >= m_text.size())
				{
					return Fail(L"Unterminated object");
				}
				if (m_text[m_pos] == ',')
				{
					++m_pos;
					continue;
				}
				if (m_text[m_pos] == '}')
				{
					++m_pos;
					return true;
				}
				return Fail(L"Expected ',' or '}'");
			}
		}

		bool ParseArray(JsonValue& out, int depth)
		{
			out = JsonValue::MakeArray();
			++m_pos; // '['
			SkipWhitespace();
			if (m_pos < m_text.size() && m_text[m_pos] == ']')
			{
				++m_pos;
				return true;
			}
			for (;;)
			{
				JsonValue item;
				if (!ParseValue(item, depth + 1))
				{
					return false;
				}
				out.Append(std::move(item));
				SkipWhitespace();
				if (m_pos >= m_text.size())
				{
					return Fail(L"Unterminated array");
				}
				if (m_text[m_pos] == ',')
				{
					++m_pos;
					continue;
				}
				if (m_text[m_pos] == ']')
				{
					++m_pos;
					return true;
				}
				return Fail(L"Expected ',' or ']'");
			}
		}

		bool ParseHex4(unsigned long& value)
		{
			if (m_pos + 4 > m_text.size())
			{
				return Fail(L"Truncated \\u escape");
			}
			value = 0;
			for (int i = 0; i < 4; ++i)
			{
				const char c = m_text[m_pos++];
				value <<= 4;
				if (c >= '0' && c <= '9') value |= static_cast<unsigned long>(c - '0');
				else if (c >= 'a' && c <= 'f') value |= static_cast<unsigned long>(c - 'a' + 10);
				else if (c >= 'A' && c <= 'F') value |= static_cast<unsigned long>(c - 'A' + 10);
				else return Fail(L"Invalid \\u escape");
			}
			return true;
		}

		bool ParseString(std::wstring& out)
		{
			++m_pos; // opening quote
			std::string utf8;
			for (;;)
			{
				if (m_pos >= m_text.size())
				{
					return Fail(L"Unterminated string");
				}
				const char c = m_text[m_pos++];
				if (c == '"')
				{
					break;
				}
				if (static_cast<unsigned char>(c) < 0x20)
				{
					return Fail(L"Control character in string");
				}
				if (c != '\\')
				{
					utf8.push_back(c);
					continue;
				}
				if (m_pos >= m_text.size())
				{
					return Fail(L"Unterminated escape");
				}
				const char e = m_text[m_pos++];
				switch (e)
				{
				case '"': utf8.push_back('"'); break;
				case '\\': utf8.push_back('\\'); break;
				case '/': utf8.push_back('/'); break;
				case 'b': utf8.push_back('\b'); break;
				case 'f': utf8.push_back('\f'); break;
				case 'n': utf8.push_back('\n'); break;
				case 'r': utf8.push_back('\r'); break;
				case 't': utf8.push_back('\t'); break;
				case 'u':
				{
					unsigned long cp = 0;
					if (!ParseHex4(cp))
					{
						return false;
					}
					if (cp >= 0xD800 && cp <= 0xDBFF)
					{
						unsigned long low = 0;
						if (m_pos + 2 <= m_text.size() && m_text[m_pos] == '\\' && m_text[m_pos + 1] == 'u')
						{
							m_pos += 2;
							if (!ParseHex4(low))
							{
								return false;
							}
						}
						if (low < 0xDC00 || low > 0xDFFF)
						{
							return Fail(L"Invalid surrogate pair");
						}
						cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
					}
					else if (cp >= 0xDC00 && cp <= 0xDFFF)
					{
						return Fail(L"Invalid surrogate pair");
					}
					AppendUtf8(utf8, cp);
					break;
				}
				default:
					return Fail(L"Invalid escape sequence");
				}
			}
			if (!Utf8ToWide(utf8, out))
			{
				return Fail(L"Invalid UTF-8 in string");
			}
			return true;
		}

		bool ParseNumber(JsonValue& out)
		{
			const size_t start = m_pos;
			while (m_pos < m_text.size())
			{
				const char c = m_text[m_pos];
				if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
				{
					++m_pos;
				}
				else
				{
					break;
				}
			}
			double value = 0.0;
			const char* first = m_text.data() + start;
			const char* last = m_text.data() + m_pos;
			const auto [ptr, ec] = std::from_chars(first, last, value);
			if (ec != std::errc() || ptr != last || !std::isfinite(value))
			{
				return Fail(L"Invalid number");
			}
			out = JsonValue::MakeNumber(value);
			return true;
		}

		const std::string& m_text;
		size_t m_pos = 0;
		std::wstring m_error;
	};

	void WriteEscaped(std::string& out, const std::wstring& text)
	{
		std::string utf8;
		if (!WideToUtf8(text, utf8))
		{
			utf8.clear();
		}
		out.push_back('"');
		for (const char c : utf8)
		{
			switch (c)
			{
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (static_cast<unsigned char>(c) < 0x20)
				{
					char buffer[8]{};
					sprintf_s(buffer, "\\u%04x", static_cast<unsigned int>(static_cast<unsigned char>(c)));
					out += buffer;
				}
				else
				{
					out.push_back(c);
				}
				break;
			}
		}
		out.push_back('"');
	}

	void WriteValue(std::string& out, const JsonValue& value, int indent)
	{
		const std::string pad(static_cast<size_t>(indent) * 2, ' ');
		const std::string childPad(static_cast<size_t>(indent + 1) * 2, ' ');
		switch (value.GetType())
		{
		case JsonValue::Type::Null:
			out += "null";
			break;
		case JsonValue::Type::Bool:
			out += value.AsBool(false) ? "true" : "false";
			break;
		case JsonValue::Type::Number:
		{
			char buffer[64]{};
			const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer) - 1, value.AsNumber(0.0));
			out.append(buffer, ec == std::errc() ? ptr : buffer);
			if (ec != std::errc())
			{
				out += "0";
			}
			break;
		}
		case JsonValue::Type::String:
			WriteEscaped(out, value.AsString(std::wstring()));
			break;
		case JsonValue::Type::Array:
		{
			if (value.Items().empty())
			{
				out += "[]";
				break;
			}
			out += "[\n";
			for (size_t i = 0; i < value.Items().size(); ++i)
			{
				out += childPad;
				WriteValue(out, value.Items()[i], indent + 1);
				out += (i + 1 < value.Items().size()) ? ",\n" : "\n";
			}
			out += pad + "]";
			break;
		}
		case JsonValue::Type::Object:
		{
			if (value.Keys().empty())
			{
				out += "{}";
				break;
			}
			out += "{\n";
			for (size_t i = 0; i < value.Keys().size(); ++i)
			{
				out += childPad;
				WriteEscaped(out, value.Keys()[i]);
				out += ": ";
				WriteValue(out, value.Items()[i], indent + 1);
				out += (i + 1 < value.Keys().size()) ? ",\n" : "\n";
			}
			out += pad + "}";
			break;
		}
		}
	}
}

bool JsonParse(const std::string& utf8, JsonValue& result, std::wstring& error)
{
	error.clear();
	Parser parser(utf8);
	JsonValue parsed;
	if (!parser.Parse(parsed, error))
	{
		return false;
	}
	result = std::move(parsed);
	return true;
}

std::string JsonSerialize(const JsonValue& value)
{
	std::string out;
	WriteValue(out, value, 0);
	out += "\n";
	return out;
}
