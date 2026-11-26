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
water_on() {  # dry the floor and turn the water back on, as a person would
    $F leak dry
    n=40; while [ $n -gt 0 ] && ! $F reopen > /dev/null 2>&1; do sleep 0.25; n=$((n - 1)); done
    until_room '"shutoff":false' 40
}

echo "== boot"
for f in valve leak lights voice radio weather; do
    expect "$f fuse comes up" $F wait $f ok 20000
done

echo "== priorities (QNX scheduler)"
for pair in fuseboxd:50 fb-valve:40 fb-leak:39 fb-lights:30 fb-voice:12 fb-radio:11 fb-weather:10; do
    prog=${pair%%:*}; prio=${pair##*:}
    expect_out "$prog runs at priority $prio" "${prio}r" pidin -p "$prog"
done

echo "== security policy, enforced by the kernel"
expect_out "leak_t may open the valve"         "probe valve: ok"     on -T leak_t    $F probe valve
expect_out "weather_t may not open the valve"  "Operation not permitted"   on -T weather_t $F probe valve
expect_out "radio_t may not open the valve"   "Operation not permitted"   on -T radio_t  $F probe valve
expect_out "voice_t may not open the valve"    "Operation not permitted"   on -T voice_t   $F probe valve
expect_out "voice_t may open the lights"       "probe lights: ok"    on -T voice_t   $F probe lights
expect_out "weather_t may not open the lights" "Operation not permitted"   on -T weather_t $F probe lights
expect_out "weather_t may not open the panel"  "Operation not permitted"   on -T weather_t $F probe panel
on -T weather_t $B/fb-valve > /tmp/fbsquat.out 2>&1 &
squat=$!
sleep 2
if alive $squat; then kill -9 $squat; bad "weather_t could register /dev/house/valve"
else ok "weather_t may not register /dev/house/valve ($(tail -1 /tmp/fbsquat.out))"; fi

$F leak wet; until_room '"shutoff":true'
$F fault weather rogue > /dev/null
n=40; while [ $n -gt 0 ] && ! $F query weather | grep -q '"valve_attempts":[2-9]'; do sleep 0.5; n=$((n - 1)); done
expect_out "rogue weather tried to turn the water on and was refused every time" '"succeeded":0' $F query weather
expect_out "voice is refused the water" "Operation not permitted" $F say turn the water on
expect "water stayed off through all of it" until_room '"shutoff":true'
$F fault weather crash > /dev/null
expect "weather restarts clean" $F wait weather ok 15000
water_on

echo "== the house keeps working"
$F leak wet;  expect "wet floor shuts the water off" until_room '"shutoff":true'
expect_out "water can't be turned back on while the floor is wet" "still wet" $F reopen
$F leak dry;  sleep 1.5
expect "water stays off after the floor dries" until_room '"shutoff":true' 1
expect_out "a person turns the water back on" "turning the water back on" $F reopen
expect "water back on" until_room '"shutoff":false' 40
expect_out "voice drives the lamp" "lights on" $F say lights on
expect "lamp is on" until_room '"lamp":true'
$F say lights off > /dev/null

echo "== pull a fuse"
vpid=$(field voice 5)
$F pull voice
expect "voice fuse goes out" $F wait voice out 5000
sleep 0.5
if alive "$vpid"; then bad "voice process still running after its fuse was pulled"; else ok "voice process stopped"; fi
$F leak wet;  expect "water shut off with voice pulled" until_room '"shutoff":true'
water_on
$F insert voice
expect "voice comes back when reseated" $F wait voice ok 15000

echo "== crash, hang, spin"
p0=$(field radio 5)
$F fault radio crash > /dev/null
n=60; while [ $n -gt 0 ] && [ "$(field radio 5)" = "$p0" ]; do sleep 0.25; n=$((n - 1)); done
[ "$(field radio 5)" != "$p0" ] && ok "crashed radio gets a new process" || bad "radio pid unchanged"
expect "crashed radio restarts" $F wait radio ok 15000

p0=$(field radio 5)
$F fault radio hang > /dev/null
$F leak wet
expect "water shut off while radio is hung" until_room '"shutoff":true'
n=60; while [ $n -gt 0 ] && [ "$(field radio 5)" = "$p0" ]; do sleep 0.25; n=$((n - 1)); done
[ "$(field radio 5)" != "$p0" ] && ok "hung radio killed and restarted" || bad "hang not noticed"
water_on

p0=$(field weather 5)
$F fault weather spin > /dev/null
sleep 0.3
$F leak wet
expect "water shut off while weather spins on every core" until_room '"shutoff":true'
n=60; while [ $n -gt 0 ] && [ "$(field weather 5)" = "$p0" ]; do sleep 0.25; n=$((n - 1)); done
[ "$(field weather 5)" != "$p0" ] && ok "spinning weather killed and restarted" || bad "spinner not stopped"
water_on

echo "== the valve driver dies"
$F leak wet; until_room '"shutoff":true'
lpid=$(field leak 5); vpid=$(field valve 5)
kill -9 "$vpid"
n=60; while [ $n -gt 0 ] && { [ "$(field valve 5)" = "$vpid" ] || [ "$(field valve 5)" = "0" ]; }; do sleep 0.25; n=$((n - 1)); done
expect "valve driver restarted" $F wait valve ok 15000
expect "water still off after the valve driver restart" until_room '"shutoff":true'
[ "$(field leak 5)" = "$lpid" ] && ok "leak rule kept running through it" || bad "leak rule restarted"
water_on

echo "== a fuse that keeps failing blows"
i=0
while [ $i -lt 6 ]; do
    $F wait radio ok 15000 > /dev/null 2>&1 || break
    $F fault radio crash > /dev/null
    sleep 0.5
    [ "$(field radio 3)" = "blown" ] && break
    i=$((i + 1))
done
expect "radio fuse blows" $F wait radio blown 15000
$F leak wet; expect "water still shut off with a blown fuse" until_room '"shutoff":true'
water_on
$F pull radio; $F wait radio out 5000 > /dev/null
$F insert radio
expect "reseated fuse starts again" $F wait radio ok 15000

echo "== the panel itself dies"
ppid=$($F status --json | sed 's/.*"panel_pid":\([0-9]*\).*/\1/')
before=$($F status | grep -E '^(valve|leak|lights|voice|radio|weather) ' | tr -s ' ' | cut -d' ' -f1,5 | tr '\n' ' ')
kill -9 "$ppid"
$F leak wet
n=60; while [ $n -gt 0 ]; do
    np=$($F status --json 2>/dev/null | sed -n 's/.*"panel_pid":\([0-9]*\).*/\1/p')
    [ -n "$np" ] && [ "$np" != "$ppid" ] && break
    sleep 0.25; n=$((n - 1))
done
[ -n "$np" ] && [ "$np" != "$ppid" ] && ok "watchdog restarted the panel" || bad "panel not restarted"
for f in valve leak lights voice radio weather; do $F wait $f ok 15000 > /dev/null 2>&1; done
after=$($F status | grep -E '^(valve|leak|lights|voice|radio|weather) ' | tr -s ' ' | cut -d' ' -f1,5 | tr '\n' ' ')
[ "$before" = "$after" ] && ok "every fuse adopted, none restarted ($after)" || bad "fuses changed: $before -> $after"
expect "leak rule shut the water off while the panel was down" until_room '"shutoff":true'
expect_out "restart recorded" "adopted after a panel restart" $F events
water_on

echo "== weather reaches the internet and nothing else"
n=60; while [ $n -gt 0 ] && ! $F query weather | grep -q '"source":"open-meteo"'; do sleep 2; n=$((n - 1)); done
src=$($F query weather | sed 's/.*"source":"\([^"]*\)".*/\1/')
if [ "$src" = "open-meteo" ]; then ok "weather fetched a real forecast ($($F query weather | sed 's/.*"rain_pct":\([-0-9]*\).*/\1/')% chance of rain)"
elif [ -n "$FB_NO_NET" ]; then ok "weather offline (FB_NO_NET set): $src"
else bad "weather could not fetch a forecast: $src"; fi

if [ -x "$B/fake-rpi-gpio" ]; then
    echo "== the GPIO server itself dies (emulated Pi)"
    $F leak wet; until_room '"shutoff":true'
    slay -s KILL fake-rpi-gpio > /dev/null 2>&1
    sleep 2
    st=$($F status | grep -c -E " (ok|starting|restarting) ")
    [ "$st" -eq 6 ] && ok "no fuse is mistaken for pulled while GPIO is down" || bad "fuses dropped with the GPIO server: $($F status | tr '\n' ' ')"
    on -T gpio_t "$B/fake-rpi-gpio" > /tmp/fusebox/gpio2.out 2>&1 &
    waitfor /dev/gpio/msg 10
    expect "GPIO server back with the room as it was" until_room '"wet":true'
    expect "water still off after the GPIO restart" until_room '"shutoff":true'
    water_on
    expect "water back on after the GPIO restart" until_room '"shutoff":false' 1
    for f in valve leak lights voice radio weather; do
        expect "$f fuse still ok after GPIO restart" $F wait $f ok 15000
    done
fi

echo "qnx-check: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
