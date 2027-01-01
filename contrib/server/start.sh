#!/bin/bash
# Container entrypoint: test backends + the Lokinet daemon in the foreground.
set -euo pipefail
HOPS=${HOPS:-4}
LOGLEVEL=${LOGLEVEL:-info}
sed "s/\${HOPS}/$HOPS/; s/\${LOGLEVEL}/$LOGLEVEL/" /etc/lokinet/lokinet.ini.in > /etc/lokinet/lokinet.ini

mkdir -p /srv/www /var/lib/lokinet
echo "hello from the test snapp" > /srv/www/index.html
[ -f /srv/www/1m.bin ] || head -c 1048576 /dev/urandom > /srv/www/1m.bin
[ -f /srv/www/32m.bin ] || head -c 33554432 /dev/urandom > /srv/www/32m.bin  # android (G58) slow-reader test
(cd /srv/www && exec python3 -m http.server 18080 --bind 0.0.0.0) &
python3 /usr/local/bin/echo-server.py --tcp 18081 --bind 0.0.0.0 &
# In TUN mode the daemon delivers quic-listen streams to its own ifaddr (10.67.0.1, tun.cpp listen()),
# not 127.0.0.1, so every backend binds all addresses (the container is isolated). UDP also arrives via TUN.
python3 /usr/local/bin/echo-server.py --udp 7000 --bind 0.0.0.0 &
python3 /usr/local/bin/echo-server.py --ws 18082 --bind 0.0.0.0 &
# TURN (check 10): long-term credentials test/test; relays bound on loopback so the peer can be the
# UDP echo above (127.0.0.1:7000); clients arrive over Lokinet UDP via the TUN (10.67.0.0/16).
turnserver -n --no-cli --no-tls --no-dtls --log-file stdout --simple-log \
    --listening-ip 0.0.0.0 --listening-port 3478 --relay-ip 127.0.0.1 --allow-loopback-peers \
    --min-port 49160 --max-port 49200 --lt-cred-mech --user test:test --realm lokinet.test --fingerprint &

exec /usr/local/bin/lokinet /etc/lokinet/lokinet.ini
