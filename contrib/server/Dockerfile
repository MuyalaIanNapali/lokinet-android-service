# Test SNApp container: the patched Lokinet 0.9.16 daemon (TUN mode) plus test backends.
# Build context: contrib/server/ with the daemon binary copied in as ./lokinet (see run-test-server.sh).
FROM ubuntu:26.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        python3 iproute2 ca-certificates coturn && rm -rf /var/lib/apt/lists/*
COPY lokinet /usr/local/bin/lokinet
COPY lokinet.ini /etc/lokinet/lokinet.ini.in
COPY echo-server.py /usr/local/bin/echo-server.py
COPY start.sh /usr/local/bin/start.sh
RUN chmod +x /usr/local/bin/lokinet /usr/local/bin/start.sh
VOLUME /var/lib/lokinet
ENTRYPOINT ["/usr/local/bin/start.sh"]
