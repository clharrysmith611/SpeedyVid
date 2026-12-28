#pragma once

#include <string>
#include <vector>

// Minimal JSON DOM used for the settings file. Text is UTF-8 on disk and UTF-16 in memory.
class JsonValue
{
public:
	enum class Type { Null, Bool, Number, String, Array, Object };

	JsonValue() = default;
	static JsonValue MakeBool(bool value);
	static JsonValue MakeNumber(double value);
	static JsonValue MakeString(std::wstring value);
	static JsonValue MakeArray();
	static JsonValue MakeObject();

	Type GetType() const { return m_type; }
	bool IsObject() const { return m_type == Type::Object; }

	// Typed accessors return the fallback when the value has a different type.
	bool AsBool(bool fallback) const;
	double AsNumber(double fallback) const;
	std::wstring AsString(const std::wstring& fallback) const;

	// Object helpers (no-ops / null for non-objects).
	const JsonValue* Find(const std::wstring& key) const;
	void Set(const std::wstring& key, JsonValue value);

	// Array helper.
	void Append(JsonValue value);

	const std::vector<JsonValue>& Items() const { return m_items; }
	const std::vector<std::wstring>& Keys() const { return m_keys; }

private:
	Type m_type = Type::Null;
	bool m_bool = false;
	double m_number = 0.0;
	std::wstring m_string;
	std::vector<std::wstring> m_keys;   // object keys, parallel to m_items
	std::vector<JsonValue> m_items;     // array items or object values
};

// Parses UTF-8 JSON text. On failure returns false and fills error.
bool JsonParse(const std::string& utf8, JsonValue& result, std::wstring& error);

// Serializes to pretty-printed UTF-8 JSON.
std::string JsonSerialize(const JsonValue& value);
