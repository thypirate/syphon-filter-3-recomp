#!/usr/bin/env bash
# Shared with the other ports: port-common/kit/build_setup_host.sh (thypirate/psx-port-common), with this port's values
# from packaging/port.env. Usage and options: that file, or --help.
exec bash "$(dirname "$0")/../port-common/kit/build_setup_host.sh" "$@"
