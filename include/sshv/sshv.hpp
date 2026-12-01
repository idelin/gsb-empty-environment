#ifndef SSHV_SSHV_HPP
#define SSHV_SSHV_HPP

// sshv: zero-dependency C++17 SSHv2 handshake verification library for
// bastion / cloud SSH access gateways. It parses raw TCP byte streams and
// enforces strict version framing, binary packet validation, weak algorithm
// blocking and the Strict KEX (CVE-2023-48795 Terrapin) state machine.

#include "sshv/byte_io.hpp"
#include "sshv/error.hpp"
#include "sshv/inspector.hpp"
#include "sshv/kexinit.hpp"
#include "sshv/namelist.hpp"
#include "sshv/packet.hpp"
#include "sshv/policy.hpp"
#include "sshv/strict_kex.hpp"
#include "sshv/version.hpp"

#endif  // SSHV_SSHV_HPP
