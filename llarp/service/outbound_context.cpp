#include <cstdlib>
#include "outbound_context.hpp"

#include <llarp/router/abstractrouter.hpp>
#include "async_key_exchange.hpp"
#include "hidden_service_address_lookup.hpp"
#include "endpoint.hpp"
#include <llarp/nodedb.hpp>
#include <llarp/profiling.hpp>
#include <llarp/util/meta/memfn.hpp>

#include "endpoint_util.hpp"
#include "service/protocol_type.hpp"

#include <random>
#include <algorithm>
#include <set>

namespace llarp
{
  namespace service
  {
    bool
    OutboundContext::Stop()
    {
      markedBad = true;
      return path::Builder::Stop();
    }

    bool
    OutboundContext::IsDone(llarp_time_t now) const
    {
      (void)now;
      return AvailablePaths(path::ePathRoleAny) == 0 && ShouldRemove();
    }

    bool
    OutboundContext::ShouldBundleRC() const
    {
      return m_Endpoint->ShouldBundleRC();
    }

    bool
    OutboundContext::HandleDataDrop(path::Path_ptr p, const PathID_t& dst, uint64_t seq)
    {
      // pick another intro
      if (dst == remoteIntro.pathID && remoteIntro.router == p->Endpoint())
      {
        LogWarn(Name(), " message ", seq, " dropped by endpoint ", p->Endpoint(), " via ", dst);
        markedBad = remoteIntro.IsExpired(Now());
        MarkCurrentIntroBad(Now());
        ShiftIntroRouter(p->Endpoint());
        UpdateIntroSet();
      }
      return true;
    }

    constexpr auto OutboundContextNumPaths = 4;

    // android (call latency): a session's round trip is our path to the remote's intro relay plus the
    // remote's path from that relay (the latency it advertises in the intro).  Upstream chose intros
    // by newness only, so a call could sit on a 1.5 s intro next to a 0.2 s one.  Prefer low
    // advertised latency; LOKINET_LATENCY_CHOICE=0 restores newness-only choice.
    static bool
    LatencyChoice()
    {
      static const bool on = [] {
        const char* e = std::getenv("LOKINET_LATENCY_CHOICE");
        return not(e and e[0] == '0');
      }();
      return on;
    }

    /// advertised latency of an intro; unknown counts as slow
    static llarp_time_t
    IntroScore(const Introduction& intro)
    {
      return intro.latency > 0s ? intro.latency : 1s;
    }

    /// intros that still have some life left are preferred by latency
    static constexpr auto IntroPreferLife = 2min;

    OutboundContext::OutboundContext(const IntroSet& introset, Endpoint* parent)
        : path::Builder{parent->Router(), OutboundContextNumPaths, parent->numHops}
        , SendContext{introset.addressKeys, {}, this, parent}
        , location{introset.addressKeys.Addr().ToKey()}
        , addr{introset.addressKeys.Addr()}
        , currentIntroSet{introset}

    {
      assert(not introset.intros.empty());
      updatingIntroSet = false;

      // pick random first intro
      auto it = introset.intros.begin();
      if (introset.intros.size() > 1)
      {
        CSRNG rng{};
        it += std::uniform_int_distribution<size_t>{0, introset.intros.size() - 1}(rng);
      }
      m_NextIntro = *it;
      if (LatencyChoice())
      {
        // the fastest of those with some life left (ties stay random: start from the random pick)
        const auto now = parent->Now();
        for (const auto& intro : introset.intros)
          if (not intro.ExpiresSoon(now, IntroPreferLife)
              and (m_NextIntro.ExpiresSoon(now, IntroPreferLife)
                   or IntroScore(intro) < IntroScore(m_NextIntro)))
            m_NextIntro = intro;
      }
      currentConvoTag.Randomize();
      lastShift = Now();
      // add send and connect timeouts to the parent endpoints path alignment timeout
      // this will make it so that there is less of a chance for timing races
      sendTimeout += parent->PathAlignmentTimeout();
      connectTimeout += parent->PathAlignmentTimeout();
    }

    OutboundContext::~OutboundContext() = default;

    /// actually swap intros
    void
    OutboundContext::SwapIntros()
    {
      if (remoteIntro != m_NextIntro)
      {
        m_SwapWanted = false;
        remoteIntro = m_NextIntro;
        m_DataHandler->PutSenderFor(currentConvoTag, currentIntroSet.addressKeys, false);
        m_DataHandler->PutIntroFor(currentConvoTag, remoteIntro);
        ShiftIntroRouter(m_NextIntro.router);
        // if we have not made a handshake to the remote endpoint do so
        if (not IntroGenerated())
        {
          KeepAlive();
        }
      }
    }

    Address
    OutboundContext::Addr() const
    {
      return addr;
    }

    bool
    OutboundContext::OnIntroSetUpdate(
        const Address&,
        std::optional<IntroSet> foundIntro,
        const RouterID& endpoint,
        llarp_time_t,
        uint64_t relayOrder)
    {
      if (markedBad)
        return true;
      updatingIntroSet = false;
      if (foundIntro)
      {
        if (foundIntro->timestampSignedAt == 0s)
        {
          LogWarn(Name(), " got introset with zero timestamp: ", *foundIntro);
          return true;
        }
        if (currentIntroSet.timestampSignedAt > foundIntro->timestampSignedAt)
        {
          LogInfo("introset is old, dropping");
          return true;
        }

        const llarp_time_t now = Now();
        if (foundIntro->IsExpired(now))
        {
          LogError("got expired introset from lookup from ", endpoint);
          return true;
        }
        currentIntroSet = *foundIntro;
        ShiftIntroRouter(RouterID{});
      }
      else if (relayOrder > 0)
      {
        ++m_LookupFails;
        LogWarn(Name(), " failed to look up introset, fails=", m_LookupFails);
      }
      return true;
    }

    bool
    OutboundContext::ReadyToSend() const
    {
      if (markedBad)
        return false;
      if (remoteIntro.router.IsZero())
        return false;
      return IntroSent() and GetPathByRouter(remoteIntro.router);
    }

    void
    OutboundContext::ShiftIntroRouter(const RouterID r)
    {
      const auto now = Now();
      Introduction selectedIntro{};
      // android (issue D): skip intros we recently found silent
      for (auto itr = m_SilentIntros.begin(); itr != m_SilentIntros.end();)
        itr = now - itr->second > 5min ? m_SilentIntros.erase(itr) : std::next(itr);
      if (LatencyChoice())
      {
        for (const auto& intro : currentIntroSet.intros)
        {
          if (m_SilentIntros.count(intro.pathID) or intro.router == r
              or intro.ExpiresSoon(now, IntroPreferLife))
            continue;
          if (selectedIntro.router.IsZero() or IntroScore(intro) < IntroScore(selectedIntro))
            selectedIntro = intro;
        }
      }
      if (selectedIntro.router.IsZero())
        for (const auto& intro : currentIntroSet.intros)
        {
          if (m_SilentIntros.count(intro.pathID))
            continue;
          if (intro.expiresAt > selectedIntro.expiresAt and intro.router != r)
          {
            selectedIntro = intro;
          }
        }
      if (selectedIntro.router.IsZero() || selectedIntro.ExpiresSoon(now))
        return;
      m_NextIntro = selectedIntro;
      lastShift = now;
    }

    void
    OutboundContext::HandlePathBuildTimeout(path::Path_ptr p)
    {
      ShiftIntroRouter(p->Endpoint());
      path::Builder::HandlePathBuildTimeout(p);
    }

    void
    OutboundContext::HandlePathBuildFailedAt(path::Path_ptr p, RouterID hop)
    {
      if (p->Endpoint() == hop)
      {
        // shift intro when we fail at the pivot
        ShiftIntroRouter(p->Endpoint());
      }
      path::Builder::HandlePathBuildFailedAt(p, hop);
    }

    void
    OutboundContext::HandlePathBuilt(path::Path_ptr p)
    {
      path::Builder::HandlePathBuilt(p);
      p->SetDataHandler([self = weak_from_this()](auto path, auto frame) {
        if (auto ptr = self.lock())
          return ptr->HandleHiddenServiceFrame(path, frame);
        return false;
      });
      p->SetDropHandler([self = weak_from_this()](auto path, auto id, auto seqno) {
        if (auto ptr = self.lock())
          return ptr->HandleDataDrop(path, id, seqno);
        return false;
      });
      if (markedBad)
      {
        // ignore new path if we are marked dead
        LogInfo(Name(), " marked bad, ignoring new path");
        p->EnterState(path::ePathIgnore, Now());
      }
      else if (p->Endpoint() == m_NextIntro.router)
      {
        // we now have a path to the next intro, swap intros.
        // android (call latency): upstream swapped whenever a path to the pre-selected next intro was
        // built, so a session on the fastest intro moved to the next one ~20 s after starting, and
        // again at every rebuild.  Swap only when we decided to move, when the current intro can't be
        // used, or when the new route is clearly faster.
        bool swap = not LatencyChoice() or m_SwapWanted or remoteIntro.router.IsZero()
            or remoteIntro.ExpiresSoon(Now(), path::intro_path_spread);
        if (not swap)
        {
          const auto cur = GetPathByRouter(remoteIntro.router);
          if (not cur)
            swap = true;
          else
          {
            const auto now_rtt = IntroScore(remoteIntro) + cur->intro.latency;
            const auto new_rtt = IntroScore(m_NextIntro) + p->intro.latency;
            swap = new_rtt + 50ms < now_rtt and new_rtt * 100 < now_rtt * 85;
            if (swap)
              LogInfo(Name(), " moving to the faster intro on ", m_NextIntro.router.ShortString(),
                      " (~", new_rtt.count(), " ms vs ~", now_rtt.count(), " ms)");
          }
        }
        if (swap)
          SwapIntros();
      }
      else if (LatencyChoice() and not remoteIntro.router.IsZero() and p->Endpoint() != remoteIntro.router)
      {
        // android (call latency): a probe path to another of the remote's intro relays (see
        // GetHopsForBuild) is built.  Our half of the round trip is only known now; move if this
        // relay's total is clearly lower.
        const Introduction* best = nullptr;
        for (const auto& intro : currentIntroSet.intros)
          if (intro.router == p->Endpoint() and not intro.ExpiresSoon(Now(), path::intro_path_spread)
              and not m_SilentIntros.count(intro.pathID)
              and (not best or IntroScore(intro) < IntroScore(*best)))
            best = &intro;
        const auto cur = GetPathByRouter(remoteIntro.router);
        if (best and cur)
        {
          const auto now_rtt = IntroScore(remoteIntro) + cur->intro.latency;
          const auto new_rtt = IntroScore(*best) + p->intro.latency;
          if (new_rtt + 50ms < now_rtt and new_rtt * 100 < now_rtt * 85)
          {
            LogInfo(Name(), " moving to the faster intro on ", best->router.ShortString(), " (~",
                    new_rtt.count(), " ms vs ~", now_rtt.count(), " ms)");
            m_NextIntro = *best;
            SwapIntros();
          }
        }
      }
    }

    void
    OutboundContext::AsyncGenIntro(const llarp_buffer_t& payload, ProtocolType t)
    {
      if (generatedIntro)
      {
        LogWarn(Name(), " dropping packet as we are not fully handshaked right now");
        return;
      }
      if (remoteIntro.router.IsZero())
      {
        LogWarn(Name(), " dropping intro frame we have no intro ready yet");
        return;
      }

      auto path = GetPathByRouter(remoteIntro.router);
      if (path == nullptr)
      {
        LogError(Name(), " has no path to ", remoteIntro.router, " when we should have had one");
        return;
      }
      auto frame = std::make_shared<ProtocolFrame>();
      frame->Clear();
      auto ex = std::make_shared<AsyncKeyExchange>(
          m_Endpoint->Loop(),
          remoteIdent,
          m_Endpoint->GetIdentity(),
          currentIntroSet.sntrupKey,
          remoteIntro,
          m_DataHandler,
          currentConvoTag,
          t);

      ex->hook = [self = shared_from_this(), path](auto frame) {
        self->m_IntroFrame = frame;  // for a re-send (G42)
        self->m_IntroPath = path;
        if (not self->Send(std::move(frame), path))
          return;
        self->m_Endpoint->Loop()->call_later(
            self->remoteIntro.latency, [self]() {
              self->sentIntro = true;
              self->m_IntroSentAt = self->Now();
            });
      };

      ex->msg.PutBuffer(payload);
      ex->msg.introReply = path->intro;
      frame->F = ex->msg.introReply.pathID;
      frame->R = 0;
      generatedIntro = true;
      // ensure we have a sender put for this convo tag
      m_DataHandler->PutSenderFor(currentConvoTag, currentIntroSet.addressKeys, false);
      // encrypt frame async
      m_Endpoint->Router()->QueueWork([ex, frame] { return AsyncKeyExchange::Encrypt(ex, frame); });

      LogInfo(Name(), " send intro frame T=", currentConvoTag);
    }

    std::string
    OutboundContext::Name() const
    {
      return "OBContext:" + currentIntroSet.addressKeys.Addr().ToString();
    }

    void
    OutboundContext::UpdateIntroSet()
    {
      constexpr auto IntrosetUpdateInterval = 10s;
      const auto now = Now();
      if (updatingIntroSet or markedBad or now < m_LastIntrosetUpdateAt + IntrosetUpdateInterval)
        return;
      LogInfo(Name(), " updating introset");
      m_LastIntrosetUpdateAt = now;
      // we want to use the parent endpoint's paths because outbound context
      // does not implement path::PathSet::HandleGotIntroMessage
      const auto paths = GetManyPathsWithUniqueEndpoints(m_Endpoint, 2, location);
      uint64_t relayOrder = 0;
      for (const auto& path : paths)
      {
        HiddenServiceAddressLookup* job = new HiddenServiceAddressLookup(
            m_Endpoint,
            util::memFn(&OutboundContext::OnIntroSetUpdate, shared_from_this()),
            location,
            PubKey{addr.as_array()},
            path->Endpoint(),
            relayOrder,
            m_Endpoint->GenTXID(),
            (IntrosetUpdateInterval / 2) + (2 * path->intro.latency) + IntrosetLookupGraceInterval);
        relayOrder++;
        if (job->SendRequestViaPath(path, m_Endpoint->Router()))
          updatingIntroSet = true;
      }
    }

    util::StatusObject
    OutboundContext::ExtractStatus() const
    {
      auto obj = path::Builder::ExtractStatus();
      obj["estimatedRTT"] = to_json(estimatedRTT);
      obj["currentConvoTag"] = currentConvoTag.ToHex();
      obj["remoteIntro"] = remoteIntro.ExtractStatus();
      obj["sessionCreatedAt"] = to_json(createdAt);
      obj["lastGoodSend"] = to_json(lastGoodSend);
      obj["lastRecv"] = to_json(m_LastInboundTraffic);
      obj["lastIntrosetUpdate"] = to_json(m_LastIntrosetUpdateAt);
      obj["seqno"] = sequenceNo;
      obj["markedBad"] = markedBad;
      obj["lastShift"] = to_json(lastShift);
      obj["remoteIdentity"] = addr.ToString();
      obj["currentRemoteIntroset"] = currentIntroSet.ExtractStatus();
      obj["nextIntro"] = m_NextIntro.ExtractStatus();
      obj["readyToSend"] = ReadyToSend();
      return obj;
    }

    void
    OutboundContext::KeepAlive()
    {
      std::array<byte_t, 64> tmp;
      llarp_buffer_t buf{tmp};
      CryptoManager::instance()->randomize(buf);
      SendPacketToRemote(buf, ProtocolType::Control);
      m_LastKeepAliveAt = Now();
    }

    bool
    OutboundContext::Pump(llarp_time_t now)
    {
      if (ReadyToSend() and remoteIntro.router.IsZero())
      {
        SwapIntros();
      }
      // Finding G23: the intro is sent once, on one path.  If it is lost the remote never learns
      // our session key, drops (then rejects) everything we send after it, and we would only give
      // up after connectTimeout (~50 s), long after the QUIC handshake (~10 s) has failed.  With
      // no reply at all a few seconds after sending it, send a fresh intro.
      // G42: re-send the very same frame (same key), and stay "sent".  Clearing sentIntro and leaving
      // it to the next packet made us not ReadyToSend, so that packet was parked behind a lookup that
      // finds this session and does nothing: the intro was never re-sent.  A new intro has a new key,
      // and if the first one was only slow the two sides would end up with different keys.
      constexpr auto IntroResendAfter = 5s;
      constexpr int MaxIntroResends = 2;
      if (ReadyToSend() and not m_GotInboundTraffic and m_IntroResends < MaxIntroResends
          and now >= m_IntroSentAt + IntroResendAfter + remoteIntro.latency * 2)
      {
        ++m_IntroResends;
        LogWarn(
            Name(), " no reply to intro T=", currentConvoTag, ", re-sending it (",
            m_IntroResends, "/", MaxIntroResends, ")");
        m_IntroSentAt = now;  // the next one is due from here, not from the first
        const auto path = m_IntroPath.lock();
        if (m_IntroFrame and path and path->IsReady() and path->Endpoint() == remoteIntro.router)
          Send(m_IntroFrame, path);
        else
        {
          // that path is gone (so is any reply to it), we need an intro with a new reply path
          generatedIntro = false;
          if (const auto maybe = m_Endpoint->MaybeGetAuthInfoForEndpoint(remoteIdent.Addr()))
            AsyncGenIntro(llarp_buffer_t{maybe->token}, ProtocolType::Auth);
          else
          {
            std::array<byte_t, 64> tmp;
            llarp_buffer_t buf{tmp};
            CryptoManager::instance()->randomize(buf);
            AsyncGenIntro(buf, ProtocolType::Control);
          }
        }
      }
      if (ReadyToSend())
      {
        // if we dont have a cached session key after sending intro we are in a fugged state so
        // expunge
        SharedSecret discardme;
        if (not m_DataHandler->GetCachedSessionKeyFor(currentConvoTag, discardme))
        {
          LogError(Name(), " no cached key after sending intro, we are in a fugged state, oh no");
          return true;
        }
      }

      ShiftSilentIntro(now, false);
      if (m_GotInboundTraffic and m_LastInboundTraffic + sendTimeout <= now)
      {
        // timeout on other side
        UpdateIntroSet();
        MarkCurrentIntroBad(now);
        ShiftIntroRouter(remoteIntro.router);
        m_SwapWanted = true;
      }
      // check for stale intros
      // update the introset if we think we need to
      if (currentIntroSet.HasStaleIntros(now, path::intro_path_spread)
          or remoteIntro.ExpiresSoon(now, path::intro_path_spread))
      {
        UpdateIntroSet();
        ShiftIntroduction(false);
      }

      if (ReadyToSend())
      {
        if (not remoteIntro.router.IsZero() and not GetPathByRouter(remoteIntro.router))
        {
          // pick another good intro if we have no path on our current intro.
          // android (call latency): upstream took the intro of one of *our* paths here (our path ID
          // at that relay), so frames went to the wrong path and were lost until the next shift.
          // Use one of the remote's intros on a relay we do have a path to, fastest first.
          const Introduction* best = nullptr;
          for (const auto& intro : currentIntroSet.intros)
          {
            if (intro.router == remoteIntro.router or intro.ExpiresSoon(now)
                or m_SilentIntros.count(intro.pathID) or not GetPathByRouter(intro.router))
              continue;
            if (not best or IntroScore(intro) < IntroScore(*best))
              best = &intro;
          }
          if (best)
          {
            LogInfo(Name(), " no path to the intro on ", remoteIntro.router.ShortString(),
                    "; using the remote's intro on ", best->router.ShortString());
            m_NextIntro = *best;
            SwapIntros();
          }
        }
      }
      // lookup router in intro if set and unknown
      if (not m_NextIntro.router.IsZero())
        m_Endpoint->EnsureRouterIsKnown(m_NextIntro.router);

      if (ReadyToSend() and not m_ReadyHooks.empty())
      {
        const auto path = GetPathByRouter(remoteIntro.router);
        if (not path)
        {
          LogWarn(Name(), " ready but no path to ", remoteIntro.router, " ???");
          return true;
        }
        for (const auto& hook : m_ReadyHooks)
          hook(this);
        m_ReadyHooks.clear();
      }

      const auto timeout = std::max(lastGoodSend, m_LastInboundTraffic);
      if (lastGoodSend > 0s and now >= timeout + (sendTimeout / 2))
      {
        // send a keep alive to keep this session alive
        KeepAlive();
        if (markedBad)
        {
          LogWarn(Name(), " keepalive timeout hit");
          return true;
        }
      }

      // check for half open state where we can send but we get nothing back
      if (m_LastInboundTraffic == 0s and now - createdAt > connectTimeout)
      {
        LogWarn(Name(), " half open state, we can send but we got nothing back");
        return true;
      }
      // if we are dead return true so we are removed
      const bool removeIt = timeout > 0s ? (now >= timeout && now - timeout > sendTimeout)
                                         : (now >= createdAt && now - createdAt > connectTimeout);
      if (removeIt)
      {
        LogInfo(Name(), " session is stale");
        return true;
      }
      return false;
    }

    void
    OutboundContext::AddReadyHook(
        std::function<void(OutboundContext*)> hook, llarp_time_t /*timeout*/)
    {
      if (ReadyToSend())
      {
        hook(this);
        return;
      }
      // android (G35): no ready-timeout timer here.  Upstream armed one with a raw `this`, but
      // IServiceLookup::TimeLeft() returns a negative delay, so it never fired and only leaked.  Do not
      // "fix" TimeLeft alone: firing would drop hooks that a slow session still needs (OnLookup does
      // not re-add them).  Callers have their own deadlines.
      m_ReadyHooks.push_back(hook);
    }

    std::optional<std::vector<RouterContact>>
    OutboundContext::GetHopsForBuild()
    {
      if (m_NextIntro.router.IsZero())
      {
        ShiftIntroduction(false);
      }
      if (m_NextIntro.router.IsZero())
        return std::nullopt;
      // android (call latency): our half of the round trip depends on which first hop our path to
      // the intro relay takes (seen 0.16-0.5 s), and sends use the fastest ready path to it.  Upstream
      // aimed every build at the pre-selected *next* intro, so the intro in use had one path.  Give
      // it PathsPerIntro paths with different first hops, then build towards the next one as before.
      // First a path to each of the ProbeIntros most promising intro relays (by the remote's
      // advertised half), so HandlePathBuilt can compare whole round trips.
      if (LatencyChoice())
      {
        constexpr size_t ProbeIntros = 3;
        constexpr size_t PathsPerIntro = 3;
        const auto now = Now();
        auto pathsTo = [&](const RouterID& r) {
          size_t n = 0;
          ForEachPath([&](const path::Path_ptr& path) {
            if (path->Endpoint() == r and (path->IsReady() or path->Status() == path::ePathBuilding))
              ++n;
          });
          return n;
        };
        std::vector<Introduction> ranked;
        for (const auto& intro : currentIntroSet.intros)
          if (not intro.ExpiresSoon(now, IntroPreferLife) and not m_SilentIntros.count(intro.pathID)
              and not m_Endpoint->SnodeBlacklist().count(intro.router))
            ranked.push_back(intro);
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
          return IntroScore(a) < IntroScore(b);
        });
        std::set<RouterID> probed;
        for (const auto& intro : ranked)
        {
          if (probed.size() >= ProbeIntros)
            break;
          if (not probed.insert(intro.router).second)
            continue;
          if (pathsTo(intro.router) == 0)
          {
            m_Endpoint->EnsureRouterIsKnown(intro.router);
            return GetHopsAlignedToForBuild(intro.router, m_Endpoint->SnodeBlacklist());
          }
        }
        if (not remoteIntro.router.IsZero()
            and not remoteIntro.ExpiresSoon(now, path::intro_path_spread)
            and pathsTo(remoteIntro.router) < PathsPerIntro)
          return GetHopsAlignedToForBuild(remoteIntro.router, m_Endpoint->SnodeBlacklist());
      }
      return GetHopsAlignedToForBuild(m_NextIntro.router, m_Endpoint->SnodeBlacklist());
    }

    bool
    OutboundContext::ShouldBuildMore(llarp_time_t now) const
    {
      if (markedBad or path::Builder::BuildCooldownHit(now))
        return false;

      if (NumInStatus(path::ePathBuilding) >= std::max(numDesiredPaths / size_t{2}, size_t{1}))
        return false;

      size_t numValidPaths = 0;
      bool havePathToNextIntro = false;
      ForEachPath([now, this, &havePathToNextIntro, &numValidPaths](path::Path_ptr path) {
        if (not path->IsReady())
          return;
        if (not path->intro.ExpiresSoon(now, path::default_lifetime - path::intro_path_spread))
        {
          numValidPaths++;
          if (path->intro.router == m_NextIntro.router)
            havePathToNextIntro = true;
        }
      });
      return numValidPaths < numDesiredPaths or not havePathToNextIntro;
    }

    void
    OutboundContext::MarkCurrentIntroBad(llarp_time_t now)
    {
      MarkIntroBad(remoteIntro, now);
    }

    void
    OutboundContext::MarkIntroBad(const Introduction&, llarp_time_t)
    {}

    bool
    OutboundContext::IntroSent() const
    {
      return sentIntro;
    }

    bool
    OutboundContext::IntroGenerated() const
    {
      return generatedIntro;
    }

    bool
    OutboundContext::ShiftIntroduction(bool rebuild)
    {
      bool success = false;
      const auto now = Now();
      if (abs(now - lastShift) < shiftTimeout)
        return false;
      bool shifted = false;
      std::vector<Introduction> intros = currentIntroSet.intros;
      if (intros.size() > 1)
      {
        std::shuffle(intros.begin(), intros.end(), CSRNG{});
      }

      // android (G52): prefer the newest usable intro on a *different* relay.  Upstream first took a
      // newer intro on the same relay, so a relay that drops much of the data (while still passing
      // latency tests) kept a session for as long as the remote kept building paths to it (seen:
      // ~64 % loss for 11 min).  Moving on at each rotation caps that to one rotation (~5 min).
      // LOKINET_INTRO_ROTATE=0 restores the old order.
      static const bool rotate = [] {
        const char* e = std::getenv("LOKINET_INTRO_ROTATE");
        return not(e and e[0] == '0');
      }();
      if (rotate and not remoteIntro.router.IsZero())
      {
        const Introduction* best = nullptr;
        // android (call latency): the fastest other relay, not the newest; and stay (take a newer
        // intro on the same relay below) when every other relay is clearly slower than this one,
        // so a call on a fast intro is not moved to a slow one every rotation.
        const bool byLatency = LatencyChoice();
        llarp_time_t current = 0s;
        for (const auto& intro : intros)
          if (intro.router == remoteIntro.router and not intro.ExpiresSoon(now)
              and (current == 0s or IntroScore(intro) < current))
            current = IntroScore(intro);
        for (const auto& intro : intros)
        {
          if (intro.router == remoteIntro.router or intro.ExpiresSoon(now))
            continue;
          if (m_Endpoint->SnodeBlacklist().count(intro.router))
            continue;
          if (m_SilentIntros.count(intro.pathID))
            continue;
          if (not best
              or (byLatency ? IntroScore(intro) < IntroScore(*best)
                            : intro.expiresAt > best->expiresAt))
            best = &intro;
        }
        if (best and byLatency and current > 0s
            and IntroScore(*best) > current + current / 4 + 50ms)
        {
          LogInfo(Name(), " rotation: staying on ", remoteIntro.router.ShortString(), " (",
                  current.count(), " ms) over ", best->router.ShortString(), " (",
                  IntroScore(*best).count(), " ms)");
          best = nullptr;
        }
        if (best)
        {
          m_Endpoint->EnsureRouterIsKnown(best->router);
          shifted = best->router != m_NextIntro.router;
          m_NextIntro = *best;
          success = true;
        }
      }

      // to find a intro on the same router as before that is newer
      for (const auto& intro : intros)
      {
        if (intro.ExpiresSoon(now))
          continue;
        if (m_Endpoint->SnodeBlacklist().count(intro.router))
          continue;
        if (not success and remoteIntro.router == intro.router)
        {
          if (intro.expiresAt > m_NextIntro.expiresAt)
          {
            success = true;
            m_NextIntro = intro;
          }
        }
      }
      if (!success)
      {
        /// pick newer intro not on same router
        for (const auto& intro : intros)
        {
          if (m_Endpoint->SnodeBlacklist().count(intro.router))
            continue;
          m_Endpoint->EnsureRouterIsKnown(intro.router);
          if (intro.ExpiresSoon(now))
            continue;
          if (m_NextIntro != intro)
          {
            if (intro.expiresAt > m_NextIntro.expiresAt)
            {
              shifted = intro.router != m_NextIntro.router;
              m_NextIntro = intro;
              success = true;
            }
          }
        }
      }
      if (m_NextIntro.router.IsZero())
        return false;
      if (shifted)
      {
        lastShift = now;
        m_SwapWanted = true;
      }
      if (rebuild && !BuildCooldownHit(Now()))
        BuildOneAlignedTo(m_NextIntro.router);
      return success;
    }

    // android (issue D): give up on a silent intro well before the QUIC idle timeout (30 s).
    // Upstream only did so after sendTimeout (40 s) without inbound traffic, so when the remote
    // stopped receiving on our intro (e.g. a SNApp that had dropped that path) the tunnel's QUIC
    // connection timed out first and the whole session was dropped.  A live remote answers within
    // SilentIntroTimeout: some of our sends are only ACKs, which get no reply, but the QUIC
    // keep-alive pings within 10 s of them and its reply takes 1-3 s (10 s here gave false
    // shifts).  `nudged`: the tunnel's liveness probe already found no reply (6 s), so move now.
    // Moving keeps the convo tag, so the QUIC connection survives the switch.
    // LOKINET_SILENT_INTRO_SHIFT=0 turns this off.
    bool
    OutboundContext::ShiftSilentIntro(llarp_time_t now, bool nudged)
    {
      static constexpr auto SilentIntroTimeout = 15s;
      // already moved during this silence and still nothing: the new intro may be dead too
      static constexpr auto SilentAgainTimeout = 8s;
      static constexpr auto MinShiftInterval = 5s;
      static const bool enabled = [] {
        const char* e = std::getenv("LOKINET_SILENT_INTRO_SHIFT");
        return not(e and e[0] == '0');
      }();
      if (not enabled or not ReadyToSend() or remoteIntro.router.IsZero())
        return false;
      const auto lastRecv = m_Endpoint->ConvoTagLastRecv(currentConvoTag);
      if (lastRecv == 0s or firstSendSinceInbound == 0s or firstSendSinceInbound <= lastRecv)
        return false;  // nothing unanswered
      const bool again = m_LastSilentShift > lastRecv;
      if (nudged)
      {
        if (now - m_LastSilentShift < MinShiftInterval)
          return true;  // just moved for this silence: the caller should wait for the new intro
      }
      else if (again ? now - m_LastSilentShift < SilentAgainTimeout
                     : now - firstSendSinceInbound < SilentIntroTimeout)
        return false;
      const RouterID silent = remoteIntro.router;
      m_SilentIntros[remoteIntro.pathID] = now;
      ShiftIntroRouter(silent);
      if (m_NextIntro.router == silent or m_NextIntro.router.IsZero())
        return false;  // no other intro to go to
      m_LastSilentShift = now;
      m_SwapWanted = true;
      LogWarn(
          Name(),
          " nothing back for ",
          (now - firstSendSinceInbound).count(),
          " ms via the intro on ",
          silent,
          nudged ? " (tunnel probe)" : "",
          "; moving to the intro on ",
          m_NextIntro.router);
      UpdateIntroSet();
      MarkCurrentIntroBad(now);
      if (GetPathByRouter(m_NextIntro.router))
        SwapIntros();
      else if (not BuildCooldownHit(now))
        BuildOneAlignedTo(m_NextIntro.router);
      return true;
    }

    void
    OutboundContext::HandlePathDied(path::Path_ptr path)
    {
      // unconditionally update introset
      UpdateIntroSet();
      const RouterID endpoint{path->Endpoint()};
      // if a path to our current intro died...
      if (endpoint == remoteIntro.router)
      {
        // figure out how many paths to this router we have
        size_t num = 0;
        ForEachPath([&](const path::Path_ptr& p) {
          if (p->Endpoint() == endpoint && p->IsReady())
            ++num;
        });
        if (num == 0)
        {
          // we have no more paths to this endpoint so we want to pivot off of it
          MarkCurrentIntroBad(Now());
          ShiftIntroRouter(endpoint);
          m_SwapWanted = true;
          if (m_NextIntro.router != endpoint)
            BuildOneAlignedTo(m_NextIntro.router);
        }
      }
    }

    bool
    OutboundContext::ShouldKeepAlive(llarp_time_t now) const
    {
      const auto SendKeepAliveInterval = sendTimeout / 2;
      if (not m_GotInboundTraffic)
        return false;
      if (m_LastInboundTraffic == 0s)
        return false;
      return (now - m_LastKeepAliveAt) >= SendKeepAliveInterval;
    }

    void
    OutboundContext::Tick(llarp_time_t now)
    {
      path::Builder::Tick(now);
      if (ShouldKeepAlive(now))
        KeepAlive();
      // android (call latency): say which route an active session uses and what it costs: our path
      // to the remote's intro relay plus the remote's advertised path latency from there.
      constexpr auto RouteLogInterval = 20s;
      if (lastGoodSend > 0s and now - lastGoodSend < 30s and now - m_LastRouteLog >= RouteLogInterval
          and not remoteIntro.router.IsZero())
      {
        m_LastRouteLog = now;
        size_t n = 0;
        ForEachPath([&](const path::Path_ptr& p) {
          if (p->IsReady() and p->Endpoint() == remoteIntro.router)
            ++n;
        });
        const auto path = GetPathByRouter(remoteIntro.router);
        const auto ours = path ? path->intro.latency : 0s;
        LogInfo(
            Name(), " route: intro ", remoteIntro.router.ShortString(), " remote ",
            remoteIntro.latency.count(), " ms + ours ", ours.count(), " ms = ~",
            (remoteIntro.latency + ours).count(), " ms rtt; ", n, " path(s) to it, ",
            currentIntroSet.intros.size(), " intros");
      }
    }

    bool
    OutboundContext::HandleHiddenServiceFrame(path::Path_ptr p, const ProtocolFrame& frame)
    {
      m_LastInboundTraffic = m_Endpoint->Now();
      m_GotInboundTraffic = true;
      m_IntroFrame.reset();  // the remote has our intro
      if (frame.R)
      {
        // handle discard
        ServiceInfo si;
        if (!m_Endpoint->GetSenderFor(frame.T, si))
        {
          LogWarn("no sender for T=", frame.T);
          return false;
        }
        // verify source
        if (!frame.Verify(si))
        {
          LogWarn("signature verification failed, T=", frame.T);
          return false;
        }
        // remove convotag it doesn't exist
        LogWarn("remove convotag T=", frame.T, " R=", frame.R);

        AuthResult result{AuthResultCode::eAuthFailed, "unknown reason"};
        if (const auto maybe = AuthResultCodeFromInt(frame.R))
          result.code = *maybe;
        SharedSecret sessionKey{};
        if (m_DataHandler->GetCachedSessionKeyFor(frame.T, sessionKey))
        {
          ProtocolMessage msg{};
          if (frame.DecryptPayloadInto(sessionKey, msg))
          {
            if (msg.proto == ProtocolType::Auth and not msg.payload.empty())
            {
              result.reason = std::string{
                  reinterpret_cast<const char*>(msg.payload.data()), msg.payload.size()};
            }
          }
        }

        m_Endpoint->RemoveConvoTag(frame.T);
        if (authResultListener)
        {
          authResultListener(result);
          authResultListener = nullptr;
        }
        return true;
      }
      std::function<void(std::shared_ptr<ProtocolMessage>)> hook = nullptr;
      if (authResultListener)
      {
        std::function<void(AuthResult)> handler = authResultListener;
        authResultListener = nullptr;
        hook = [handler](std::shared_ptr<ProtocolMessage> msg) {
          AuthResult result{AuthResultCode::eAuthAccepted, "OK"};
          if (msg->proto == ProtocolType::Auth and not msg->payload.empty())
          {
            result.reason = std::string{
                reinterpret_cast<const char*>(msg->payload.data()), msg->payload.size()};
          }
          handler(result);
        };
      }
      const auto& ident = m_Endpoint->GetIdentity();
      if (not frame.AsyncDecryptAndVerify(m_Endpoint->Loop(), p, ident, m_Endpoint, hook))
      {
        // send reset convo tag message
        LogError("failed to decrypt and verify frame");
        ProtocolFrame f;
        f.R = 1;
        f.T = frame.T;
        f.F = p->intro.pathID;

        f.Sign(ident);
        {
          LogWarn("invalidating convotag T=", frame.T);
          m_Endpoint->RemoveConvoTag(frame.T);
          m_Endpoint->m_SendQueue.tryPushBack(
              SendEvent_t{std::make_shared<routing::PathTransferMessage>(f, frame.F), p});
        }
      }
      return true;
    }

    void
    OutboundContext::SendPacketToRemote(const llarp_buffer_t& buf, service::ProtocolType t)
    {
      AsyncEncryptAndSendTo(buf, t);
    }

  }  // namespace service

}  // namespace llarp
