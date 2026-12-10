#!/bin/bash
#
# Copyright (c) 2018 Intel Corporation
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#    http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

usage() {
    cat <<EOF
$0 [--iface|-i <interface>] [--out|-o <interface>] [start|up|stop|down]
               [any optional parameters for "ip tuntap add"]

Creates the TAP interface (default "zeth") that the native_sim samples use,
with the host at 192.0.2.2, and NATs the device's traffic out through the
host's outgoing interface (default: the interface of the default route).

Without start or stop, the script waits until CTRL-c and then removes the
interface and the rules again. With "start" it returns, and "stop" removes
them later.

Only traffic to and from the TAP interface is forwarded. IPv4 forwarding is
turned on while the interface exists; stopping restores the previous setting.

Examples:

$ setup-net.sh user \$USER
$ setup-net.sh --out eth0 start user \$USER
do your things here
$ setup-net.sh stop
EOF
    exit
}

IFACE=zeth
OUT_INTERFACE=
ACTION=
IP_ARGS=()

while [ $# -gt 0 ]; do
    case "$1" in
        -h|--help) usage ;;
        -i|--iface|-o|--out)
            if [ $# -lt 2 ] || [ -z "$2" ]; then
                echo "$1 needs an interface name, see --help" >&2
                exit 1
            fi
            case "$1" in
                -i|--iface) IFACE="$2" ;;
                *) OUT_INTERFACE="$2" ;;
            esac
            shift 2 ;;
        start|up) ACTION=start; shift ;;
        stop|down) ACTION=stop; shift ;;
        *) IP_ARGS+=("$1"); shift ;;
    esac
done

if [ "$(id -u)" != 0 ]; then
    echo "Run this script as a root user!"
    exec sudo "$0" --iface "$IFACE" ${OUT_INTERFACE:+--out "$OUT_INTERFACE"} $ACTION "${IP_ARGS[@]}"
fi

HWADDR="00:00:5e:00:53:ff"

IPV6_ADDR_1="2001:db8::2"
IPV6_ROUTE_1="2001:db8::/64"

IPV4_ADDR_1="192.0.2.2/24"
IPV4_NET="192.0.2.0/24"

# Remembers the outgoing interface and the forwarding setting from before
# "start", for "stop".
STATE_FILE="/run/setup-net-${IFACE}.state"

if [ -z "$OUT_INTERFACE" ] && [ "$ACTION" = stop ] && [ -f "$STATE_FILE" ]; then
    OUT_INTERFACE=$(sed -n 2p "$STATE_FILE")
fi
if [ -z "$OUT_INTERFACE" ]; then
    OUT_INTERFACE=$(ip route show default | awk '/default/ { for (i = 1; i < NF; i++) if ($i == "dev") { print $(i + 1); exit } }')
fi
if [ -z "$OUT_INTERFACE" ] && [ "$ACTION" != stop ]; then
    echo "No default route; give the outgoing interface with --out" >&2
    exit 1
fi

# The rules, as iptables arguments after -A/-D. Only the TAP network is
# forwarded and NATed.
RULE_FWD_OUT=(FORWARD -i "$IFACE" -o "$OUT_INTERFACE" -s "$IPV4_NET" -j ACCEPT)
RULE_FWD_IN=(FORWARD -i "$OUT_INTERFACE" -o "$IFACE" -d "$IPV4_NET" -m conntrack --ctstate RELATED,ESTABLISHED -j ACCEPT)
RULE_NAT=(POSTROUTING -t nat -s "$IPV4_NET" -o "$OUT_INTERFACE" -j MASQUERADE)

start() {
    echo "Creating $IFACE, NAT through $OUT_INTERFACE"
    ip tuntap add "$IFACE" mode tap "${IP_ARGS[@]}" || exit 1

    ip link set dev "$IFACE" up
    ip link set dev "$IFACE" address $HWADDR

    ip -6 address add $IPV6_ADDR_1 dev "$IFACE" nodad
    ip -6 route add $IPV6_ROUTE_1 dev "$IFACE"
    ip address add $IPV4_ADDR_1 dev "$IFACE"
    ip route add $IPV4_NET dev "$IFACE" > /dev/null 2>&1

    printf '%s\n%s\n' "$(sysctl -n net.ipv4.ip_forward)" "$OUT_INTERFACE" > "$STATE_FILE"
    sysctl -q -w net.ipv4.ip_forward=1
    iptables -I "${RULE_FWD_OUT[@]}"
    iptables -I "${RULE_FWD_IN[@]}"
    iptables -A "${RULE_NAT[@]}"
}

stop() {
    if [ -n "$OUT_INTERFACE" ]; then
        iptables -D "${RULE_NAT[@]}" 2> /dev/null
        iptables -D "${RULE_FWD_IN[@]}" 2> /dev/null
        iptables -D "${RULE_FWD_OUT[@]}" 2> /dev/null
    fi
    if [ -f "$STATE_FILE" ]; then
        sysctl -q -w net.ipv4.ip_forward="$(sed -n 1p "$STATE_FILE")"
        rm -f "$STATE_FILE"
    fi

    echo "Removing $IFACE"
    ip link set "$IFACE" down 2> /dev/null
    ip tuntap del "$IFACE" mode tap
}

case "$ACTION" in
    start) start ;;
    stop) stop ;;
    *)
        STOPPED=0
        trap 'STOPPED=1' INT TERM
        start
        while [ $STOPPED -eq 0 ]; do
            sleep 1 &
            wait $!
        done
        stop
        ;;
esac
