FROM ubuntu:26.04
RUN timeout 300 sh -ec 'apt-get -o Acquire::Retries=1 -o Acquire::http::Timeout=15 update && DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::Retries=1 -o Acquire::http::Timeout=15 install -y --no-install-recommends g++-15 cmake ninja-build libgtest-dev libtbb-dev libboost-dev clang-format-19 binutils'
