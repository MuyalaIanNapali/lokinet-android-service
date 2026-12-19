# Test client container (plan §6.9 R1/R5): the host-built helper runs here with its own network
# namespace, next to coturn's turnutils_uclient.  Build: docker build -t lokinet-test-client tools/client-image
FROM ubuntu:26.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        python3 coturn ca-certificates && rm -rf /var/lib/apt/lists/*
