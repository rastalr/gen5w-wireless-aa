#!/bin/bash
# Switch wifi1b back to client (end of the pure-AA session).
exec 3<>/dev/tcp/127.0.0.1/8093
printf "POST /mode?value=client HTTP/1.0\r\nContent-Length: 0\r\n\r\n" >&3
cat <&3 >/tmp/aa_ap_off.log 2>&1
