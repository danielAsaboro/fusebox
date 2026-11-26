#!/bin/sh
# On-target checks for fusebox on QNX 8.0 (QEMU x86_64 or the Pi 5).
#
#   sh qnx-check.sh            # fuseboxd already running under the policy
#
# Behaviour only: every check asserts what happens, never how fast.
# Expects the fusebox binaries in $FB_DIR (default /data/fusebox).
B=${FB_DIR:-/data/fusebox}
F=$B/fbctl
pass=0
fail=0
ok()  { echo "ok    $1"; pass=$((pass + 1)); }
bad() { echo "FAIL  $1"; fail=$((fail + 1)); }

# expect NAME CMD...: passes when CMD exits 0
expect() {
    name=$1; shift
    if "$@" > /tmp/fbcheck.out 2>&1; then ok "$name"
    else bad "$name: $(head -3 /tmp/fbcheck.out | tr '\n' ' ')"; fi
}
# expect_out NAME PATTERN CMD...: passes when CMD's output contains PATTERN
expect_out() {
    name=$1; pat=$2; shift 2
    "$@" > /tmp/fbcheck.out 2>&1
    if grep -q -- "$pat" /tmp/fbcheck.out; then ok "$name"
    else bad "$name: wanted '$pat', got: $(head -3 /tmp/fbcheck.out | tr '\n' ' ')"; fi
}
field() { $F status | grep "^$1 " | tr -s ' ' | cut -d' ' -f"$2"; }  # 3=state 5=pid 6=restarts
room()  { $F status | grep '^room:'; }
until_room() {  # until_room PATTERN [tries]
    n=${2:-60}
    while [ "$n" -gt 0 ]; do room | grep -q -- "$1" && return 0; sleep 0.25; n=$((n - 1)); done
    return 1
}
alive() { kill -0 "$1" 2>/dev/null; }

echo "== boot"
for f in valve leak lights voice zigbee weather; do
    expect "$f fuse comes up" $F wait $f ok 20000
done

echo "== priorities (QNX scheduler)"
for pair in fuseboxd:50 fb-valve:40 fb-leak:39 fb-lights:30 fb-voice:12 fb-zigbee:11 fb-weather:10; do
    prog=${pair%%:*}; prio=${pair##*:}
    expect_out "$prog runs at priority $prio" "${prio}r" pidin -p "$prog"
done

echo "== security policy, enforced by the kernel"
expect_out "leak_t may open the valve"         "probe valve: ok"     on -T leak_t    $F probe valve
expect_out "weather_t may not open the valve"  "Operation not permitted"   on -T weather_t $F probe valve
expect_out "zigbee_t may not open the valve"   "Operation not permitted"   on -T zigbee_t  $F probe valve
expect_out "voice_t may not open the valve"    "Operation not permitted"   on -T voice_t   $F probe valve
expect_out "voice_t may open the lights"       "probe lights: ok"    on -T voice_t   $F probe lights
expect_out "weather_t may not open the lights" "Operation not permitted"   on -T weather_t $F probe lights
expect_out "weather_t may not open the panel"  "Operation not permitted"   on -T weather_t $F probe panel
on -T weather_t $B/fb-valve > /tmp/fbsquat.out 2>&1 &
squat=$!
sleep 2
if alive $squat; then kill -9 $squat; bad "weather_t could register /dev/house/valve"
else ok "weather_t may not register /dev/house/valve ($(tail -1 /tmp/fbsquat.out))"; fi

n=40; while [ $n -gt 0 ] && ! $F query weather | grep -q '"valve_attempts":[1-9]'; do sleep 0.5; n=$((n - 1)); done
expect_out "weather fuse tried the valve and was refused every time" '"succeeded":0' $F query weather
expect_out "voice is refused the pump" "Operation not permitted" $F say run the pump

echo "== the house keeps working"
$F leak wet;  expect "wet floor runs the pump" until_room '"pump":true'
$F leak dry;  expect "dry floor stops the pump" until_room '"pump":false' 80
expect_out "voice drives the lamp" "lights on" $F say lights on
expect "lamp is on" until_room '"lamp":true'
$F say lights off > /dev/null

echo "== pull a fuse"
vpid=$(field voice 5)
$F pull voice
expect "voice fuse goes out" $F wait voice out 5000
sleep 0.5
if alive "$vpid"; then bad "voice process still running after its fuse was pulled"; else ok "voice process stopped"; fi
$F leak wet;  expect "pump runs with voice pulled" until_room '"pump":true'
$F leak dry;  until_room '"pump":false' 80
$F insert voice
expect "voice comes back when reseated" $F wait voice ok 15000

echo "== crash, hang, spin"
p0=$(field zigbee 5)
$F fault zigbee crash > /dev/null
n=60; while [ $n -gt 0 ] && [ "$(field zigbee 5)" = "$p0" ]; do sleep 0.25; n=$((n - 1)); done
[ "$(field zigbee 5)" != "$p0" ] && ok "crashed zigbee gets a new process" || bad "zigbee pid unchanged"
expect "crashed zigbee restarts" $F wait zigbee ok 15000

p0=$(field zigbee 5)
$F fault zigbee hang > /dev/null
$F leak wet
expect "pump runs while zigbee is hung" until_room '"pump":true'
n=60; while [ $n -gt 0 ] && [ "$(field zigbee 5)" = "$p0" ]; do sleep 0.25; n=$((n - 1)); done
[ "$(field zigbee 5)" != "$p0" ] && ok "hung zigbee killed and restarted" || bad "hang not noticed"
$F leak dry; until_room '"pump":false' 80

p0=$(field weather 5)
$F fault weather spin > /dev/null
sleep 0.3
$F leak wet
expect "pump runs while weather spins on every core" until_room '"pump":true'
n=60; while [ $n -gt 0 ] && [ "$(field weather 5)" = "$p0" ]; do sleep 0.25; n=$((n - 1)); done
[ "$(field weather 5)" != "$p0" ] && ok "spinning weather killed and restarted" || bad "spinner not stopped"
$F leak dry; until_room '"pump":false' 80

echo "== the valve driver dies"
$F leak wet; until_room '"pump":true'
lpid=$(field leak 5); vpid=$(field valve 5)
kill -9 "$vpid"
n=60; while [ $n -gt 0 ] && { [ "$(field valve 5)" = "$vpid" ] || [ "$(field valve 5)" = "0" ]; }; do sleep 0.25; n=$((n - 1)); done
expect "valve driver restarted" $F wait valve ok 15000
expect "leak rule turns the pump back on" until_room '"pump":true'
[ "$(field leak 5)" = "$lpid" ] && ok "leak rule kept running through it" || bad "leak rule restarted"
$F leak dry; until_room '"pump":false' 80

echo "== a fuse that keeps failing blows"
i=0
while [ $i -lt 6 ]; do
    $F wait zigbee ok 15000 > /dev/null 2>&1 || break
    $F fault zigbee crash > /dev/null
    sleep 0.5
    [ "$(field zigbee 3)" = "blown" ] && break
    i=$((i + 1))
done
expect "zigbee fuse blows" $F wait zigbee blown 15000
$F leak wet; expect "pump still runs with a blown fuse" until_room '"pump":true'
$F leak dry; until_room '"pump":false' 80
$F pull zigbee; $F wait zigbee out 5000 > /dev/null
$F insert zigbee
expect "reseated fuse starts again" $F wait zigbee ok 15000

if [ -x "$B/fake-rpi-gpio" ]; then
    echo "== the GPIO server itself dies (emulated Pi)"
    $F leak wet; until_room '"pump":true'
    slay -s KILL fake-rpi-gpio > /dev/null 2>&1
    sleep 2
    st=$($F status | grep -c -E " (ok|starting|restarting) ")
    [ "$st" -eq 6 ] && ok "no fuse is mistaken for pulled while GPIO is down" || bad "fuses dropped with the GPIO server: $($F status | tr '\n' ' ')"
    on -T gpio_t "$B/fake-rpi-gpio" > /tmp/fusebox/gpio2.out 2>&1 &
    waitfor /dev/gpio/msg 10
    expect "GPIO server back with the room as it was" until_room '"wet":true'
    expect "pump still commanded after GPIO restart" until_room '"pump":true'
    $F leak dry
    expect "dry floor stops the pump again" until_room '"pump":false' 80
    for f in valve leak lights voice zigbee weather; do
        expect "$f fuse still ok after GPIO restart" $F wait $f ok 15000
    done
fi

echo "qnx-check: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
