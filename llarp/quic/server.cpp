#include "server.hpp"
#include <llarp/util/logging.hpp>
#include <llarp/util/logging/buffer.hpp>

#include <variant>
#include <uvw/loop.h>

#include <stdexcept>
#include <tuple>
#include <variant>

namespace llarp::quic
{
  std::shared_ptr<Connection>
  Server::accept_initial_connection(const Packet& p)
  {
    LogDebug("Accepting new connection");

    // This is a new incoming connection
    ngtcp2_pkt_hd hd;
    auto rv = ngtcp2_accept(&hd, u8data(p.data), p.data.size());

    // android (G33): ngtcp2 0.1 returns NGTCP2_ERR_* codes here, not the -1 / 1 of older releases.
    // Checking only -1 / 1 let every non-Initial packet (e.g. a 1-RTT packet from a client whose
    // connection we already dropped) through with `hd` unset, and the Connection constructed from
    // that garbage crashed the daemon.
    if (rv == NGTCP2_ERR_VERSION_NEGOTIATION)
    {  // Invalid/unexpected version, send a version negotiation
      LogDebug("Invalid/unsupported version; sending version negotiation");
      send_version_negotiation(
          version_info{hd.version, hd.dcid.data, hd.dcid.datalen, hd.scid.data, hd.scid.datalen},
          p.path.remote);
      return nullptr;
    }

    if (rv != 0)
    {  // not an acceptable Initial (short header, 0-RTT, too small, malformed): drop it
      LogDebug(
          "Dropping packet with no connection (not an acceptable Initial: ",
          ngtcp2_strerror(rv),
          "), length=",
          p.data.size());
      return nullptr;
    }

    if (hd.type == NGTCP2_PKT_0RTT)
    {
      LogWarn("Received 0-RTT packet, which shouldn't happen in our implementation; dropping");
      return nullptr;
    }

    if (hd.type == NGTCP2_PKT_INITIAL && hd.token.len)
    {
      // This is a normal QUIC thing, but we don't do it:
      LogWarn("Unexpected token in initial packet");
    }

    // create and store Connection
    for (;;)
    {
      if (auto [it, ins] = conns.emplace(ConnectionID::random(), primary_conn_ptr{}); ins)
      {
        auto connptr = std::make_shared<Connection>(*this, it->first, hd, p.path);
        it->second = connptr;
        // Also route the client's original destination CID to this connection: a retransmitted
        // Initial still carries it, and without this alias every retransmit was accepted as a
        // brand-new duplicate connection (finding G16).
        if (hd.dcid.datalen > 0 && hd.dcid.datalen <= ConnectionID::max_size())
          conns.emplace(ConnectionID{hd.dcid.data, hd.dcid.datalen}, connptr->weak_from_this());
        return connptr;
      }
    }
  }

  size_t
  Server::write_packet_header(nuint16_t pport, uint8_t ecn)
  {
    buf_[0] = SERVER_TO_CLIENT;
    std::memcpy(&buf_[1], &pport.n, 2);  // remote quic pseudo-port (network order u16)
    buf_[3] = std::byte{ecn};
    return 4;
  }

}  // namespace llarp::quic
