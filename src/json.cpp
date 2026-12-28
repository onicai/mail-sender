#include "json.h"

#include <cstdint>
#include <cstdlib>

namespace json {

namespace {

const int k_max_depth = 32;

void append_utf8(std::string &out, uint32_t code) {
  if (code < 0x80) {
    out += static_cast<char>(code);
  } else if (code < 0x800) {
    out += static_cast<char>(0xc0 | (code >> 6));
    out += static_cast<char>(0x80 | (code & 0x3f));
  } else if (code < 0x10000) {
    out += static_cast<char>(0xe0 | (code >> 12));
    out += static_cast<char>(0x80 | ((code >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (code & 0x3f));
  } else {
    out += static_cast<char>(0xf0 | (code >> 18));
    out += static_cast<char>(0x80 | ((code >> 12) & 0x3f));
    out += static_cast<char>(0x80 | ((code >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (code & 0x3f));
  }
}

class Parser {
public:
  explicit Parser(const std::string &text) : m_text(text) {}

  std::optional<Value> whole() {
    Value value;
    if (!read(value, 0)) return std::nullopt;
    space();
    if (m_at != m_text.size()) return std::nullopt;
    return value;
  }

private:
  char peek() const { return m_at < m_text.size() ? m_text[m_at] : '\0'; }

  void space() {
    while (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r')
      ++m_at;
  }

  bool take(char c) {
    if (peek() != c || m_at >= m_text.size()) return false;
    ++m_at;
    return true;
  }

  bool word(const char *w) {
    const std::string want(w);
    if (m_text.compare(m_at, want.size(), want) != 0) return false;
    m_at += want.size();
    return true;
  }

  bool hex4(uint32_t &out) {
    out = 0;
    for (int i = 0; i < 4; ++i, ++m_at) {
      const char c = peek();
      uint32_t digit = 0;
      if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        digit = static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        digit = static_cast<uint32_t>(c - 'A' + 10);
      else return false;
      out = out << 4 | digit;
    }
    return true;
  }

  bool escape(std::string &out) {
    const char c = peek();
    ++m_at;
    switch (c) {
    case '"':
    case '\\':
    case '/':
      out += c;
      return true;
    case 'b':
      out += '\b';
      return true;
    case 'f':
      out += '\f';
      return true;
    case 'n':
      out += '\n';
      return true;
    case 'r':
      out += '\r';
      return true;
    case 't':
      out += '\t';
      return true;
    case 'u':
      break;
    default:
      return false;
    }
    uint32_t code = 0;
    if (!hex4(code)) return false;
    if (code >= 0xd800 && code < 0xdc00) {
      uint32_t low = 0;
      if (!take('\\') || !take('u') || !hex4(low) || low < 0xdc00 ||
          low > 0xdfff)
        return false;
      code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
    } else if (code >= 0xdc00 && code < 0xe000) {
      return false;
    }
    append_utf8(out, code);
    return true;
  }

  bool string(std::string &out) {
    if (!take('"')) return false;
    while (m_at < m_text.size()) {
      const char c = m_text[m_at];
      if (static_cast<unsigned char>(c) < 0x20) return false;
      ++m_at;
      if (c == '"') return true;
      if (c != '\\') out += c;
      else if (!escape(out)) return false;
    }
    return false;
  }

  bool digits() {
    const size_t begin = m_at;
    while (peek() >= '0' && peek() <= '9')
      ++m_at;
    return m_at > begin;
  }

  bool number(double &out) {
    const size_t begin = m_at;
    take('-');
    if (!take('0') && !digits()) return false;
    if (take('.') && !digits()) return false;
    if (take('e') || take('E')) {
      if (!take('+')) take('-');
      if (!digits()) return false;
    }
    out = std::strtod(m_text.substr(begin, m_at - begin).c_str(), nullptr);
    return true;
  }

  bool list(Value &out, int depth) {
    ++m_at;
    space();
    if (take(']')) return true;
    while (true) {
      if (!read(out.items.emplace_back(), depth + 1)) return false;
      space();
      if (take(']')) return true;
      if (!take(',')) return false;
    }
  }

  bool object(Value &out, int depth) {
    ++m_at;
    space();
    if (take('}')) return true;
    while (true) {
      space();
      if (!string(out.names.emplace_back())) return false;
      space();
      if (!take(':') || !read(out.values.emplace_back(), depth + 1))
        return false;
      space();
      if (take('}')) return true;
      if (!take(',')) return false;
    }
  }

  bool read(Value &out, int depth) {
    if (depth > k_max_depth) return false;
    space();
    switch (peek()) {
    case '{':
      out.kind = Value::Kind::Object;
      return object(out, depth);
    case '[':
      out.kind = Value::Kind::List;
      return list(out, depth);
    case '"':
      out.kind = Value::Kind::Text;
      return string(out.text);
    case 't':
      out.kind = Value::Kind::Bool;
      out.yes = true;
      return word("true");
    case 'f':
      out.kind = Value::Kind::Bool;
      return word("false");
    case 'n':
      return word("null");
    default:
      out.kind = Value::Kind::Number;
      return number(out.number);
    }
  }

  const std::string &m_text;
  size_t m_at{0};
};

} // namespace

std::string quote(const std::string &text) {
  static const char *const digits = "0123456789abcdef";
  std::string out;
  out.reserve(text.size() + text.size() / 16 + 2);
  out += '"';
  for (const char c : text) {
    const auto byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c == '\n') { // the three that a mail is full of
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else if (byte < 0x20 || byte == 0x7f) {
      out += "\\u00";
      out += digits[byte >> 4];
      out += digits[byte & 0xf];
    } else {
      out += c;
    }
  }
  out += '"';
  return out;
}

const Value &Value::operator[](const std::string &name) const {
  static const Value null;
  for (size_t i = 0; i < values.size(); ++i) {
    if (names[i] == name) return values[i];
  }
  return null;
}

std::optional<Value> parse(const std::string &text) {
  return Parser(text).whole();
}

} // namespace json
