#include <bytes/bytes.h>

#include <namespace.h>
#include <stdexcept>

namespace MLS_NAMESPACE::bytes_ns {

bool
bytes::operator==(const bytes& other) const
{
  return *this == other._data;
}

bool
bytes::operator!=(const bytes& other) const
{
  return !(*this == other._data);
}

bool
bytes::operator==(const std::vector<uint8_t>& other) const
{
  const size_t size = other.size();
  if (_data.size() != size) {
    return false;
  }

  unsigned char diff = 0;
  for (size_t i = 0; i < size; ++i) {
    diff |= (_data.at(i) ^ other.at(i));
  }
  return (diff == 0);
}

bool
bytes::operator!=(const std::vector<uint8_t>& other) const
{
  return !(*this == other);
}

bytes&
bytes::operator+=(const bytes& other)
{
  // Not sure what the default argument is here
  // NOLINTNEXTLINE(fuchsia-default-arguments)
  _data.insert(end(), other.begin(), other.end());
  return *this;
}

bytes
bytes::operator+(const bytes& rhs) const
{
  bytes out = *this;
  out += rhs;
  return out;
}

bool
bytes::operator<(const bytes& rhs) const
{
  return _data < rhs._data;
}

bytes
bytes::operator^(const bytes& rhs) const
{
  if (size() != rhs.size()) {
    throw std::invalid_argument("XOR with unequal size");
  }

  bytes out = *this;
  for (size_t i = 0; i < size(); ++i) {
    out.at(i) ^= rhs.at(i);
  }
  return out;
}

std::string
to_ascii(const bytes& data)
{
  return { data.begin(), data.end() };
}

bytes
from_ascii(const std::string& ascii)
{
  return std::vector<uint8_t>(ascii.begin(), ascii.end());
}

std::string
to_hex(const bytes& data)
{
  // discordnx: no iostreams
  static const char digits[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(data.size() * 2);
  for (const auto& byte : data) {
    hex += digits[byte >> 4];
    hex += digits[byte & 15];
  }
  return hex;
}

bytes
from_hex(const std::string& hex)
{
  if (hex.length() % 2 == 1) {
    throw std::invalid_argument("Odd-length hex string");
  }

  auto len = hex.length() / 2;
  auto out = bytes(len);
  for (size_t i = 0; i < len; i += 1) {
    const std::string byte = hex.substr(2 * i, 2);
    out.at(i) = static_cast<uint8_t>(strtol(byte.c_str(), nullptr, 16));
  }

  return out;
}


bool
operator==(const std::vector<uint8_t>& lhs, const bytes_ns::bytes& rhs)
{
  return rhs == lhs;
}

bool
operator!=(const std::vector<uint8_t>& lhs, const bytes_ns::bytes& rhs)
{
  return rhs != lhs;
}

} // namespace MLS_NAMESPACE::bytes_ns
