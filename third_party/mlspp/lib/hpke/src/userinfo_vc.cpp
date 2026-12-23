// discordnx: calls only use basic credentials, so every other kind is refused here.
#include <hpke/userinfo_vc.h>
#include <namespace.h>
#include <stdexcept>

namespace MLS_NAMESPACE::hpke {

struct UserInfoVC::ParsedCredential
{};

[[noreturn]] static void
refuse()
{
  throw std::runtime_error("UserInfo credentials are not supported");
}

UserInfoClaims
UserInfoClaims::from_json(const std::string&)
{
  refuse();
}

UserInfoVC::UserInfoVC(std::string)
{
  refuse();
}

const Signature&
UserInfoVC::signature_algorithm() const
{
  refuse();
}

std::string
UserInfoVC::issuer() const
{
  refuse();
}

std::optional<std::string>
UserInfoVC::key_id() const
{
  refuse();
}

bool
UserInfoVC::valid_from(const Signature::PublicKey&) const
{
  return false;
}

const std::string&
UserInfoVC::raw_credential() const
{
  return raw;
}

const UserInfoClaims&
UserInfoVC::subject() const
{
  refuse();
}

std::chrono::system_clock::time_point
UserInfoVC::not_before() const
{
  refuse();
}

std::chrono::system_clock::time_point
UserInfoVC::not_after() const
{
  refuse();
}

const Signature::PublicJWK&
UserInfoVC::public_key() const
{
  refuse();
}

bool
operator==(const UserInfoVC& lhs, const UserInfoVC& rhs)
{
  return lhs.raw == rhs.raw;
}

} // namespace MLS_NAMESPACE::hpke
