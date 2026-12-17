"""Run only in the local ARM emulator. The guest has no host disk passthrough."""
from pathlib import Path
import tempfile, subprocess, os
base=Path(__file__).resolve().parent
tc=Path('/root/qnx65-armv7-toolchain/tests')
with tempfile.TemporaryDirectory(prefix='hud-ifs-') as temp:
 d=Path(temp)
 (d/'qemu').symlink_to(tc/'qemu')
 script=(tc/'qemu-run.sh').read_text().replace('procnto-smp -vvv','procnto-smp')
 script=script.replace('cp "$BIN" "$WORK/$NAME"', 'cp "$BIN" "$WORK/$NAME"\ncp "$HERE/"*.guest "$WORK/"')
 script=script.replace('    $NAME\n','''    pipe &
    CACHE_NOP=1 devb-ram ram nodinit,capacity=65536 blk cache=512k &
    waitfor /dev/hd0 6
    mkqnx6fs -q /dev/hd0
    mount -t qnx6 -o sync=optional /dev/hd0 /fs/sda0
    mount
    [+session] starter
''')
 script=script.replace('$NAME\nEOF','''[data=copy]
$NAME
starter
libcam.so.2
libblkcache.so.2
devb-ram
io-blk.so
cam-disk.so
fs-qnx6.so
pipe
mkqnx6fs
ksh
pidin
mount
cat
sleep
cp
rm
mkdir
mv
chmod
ls
[type=link] /bin/sh=/proc/boot/ksh
[type=link] /bin=/proc/boot
main.guest
install.guest
update.guest
uninstall.guest
late.guest
[+raw] hud.guest
[+raw] waze.guest
[+raw] hg.guest
EOF''')
 script=script.replace('export MKIFS_PATH=/w:', 'export MKIFS_PATH=/w:$T/sbin:$T/lib/dll:')
 (d/'starter.guest').write_text("""#include <signal.h>
#include <process.h>
#include <unistd.h>
#include <stdio.h>
int main(void) {
 sigset_t all; sigemptyset(&all); sigprocmask(SIG_SETMASK,&all,NULL);
 signal(SIGCHLD,SIG_DFL);
 int rc=spawnl(P_WAIT,"/proc/boot/ksh","sh","/proc/boot/main.guest",(char *)0);
 printf("GUEST_EXIT=%d\\n",rc);
 return rc!=0;
}
""")
 script=script.replace('mkifs test.build ifs.bin', '$P-gcc -x c starter.guest -o starter && mkifs test.build ifs.bin')
 # This guest runs multiple services. Read the status of the test shell,
 # not a process number assumed by the single-executable toolchain runner.
 script=script.split('# Exit with the program')[0]
 (d/'run.sh').write_text(script)
 for op in ['install','update','uninstall']:
  s=(base.parent/'transaction.sh').read_text().replace('@TOKEN@','fixture').replace('@OP@',op)
  s=s.replace('@CARPLAY_GUARD@',(base/'carplay.sh').read_text())
  s=s.replace('/var/opt/','/fs/sda0/var/opt/').replace('PATH=/bin:', 'PATH=/proc/boot:/bin:')
  (d/(op+'.guest')).write_text(s)
 for short,name in [('hud','libnbt_carplay_hud_real.so'),('hg','cphud-hg'),('waze','cphud-waze')]:
  (d/(short+'.guest')).write_bytes((base.parent.parent/'build'/name).read_bytes())
 # Inject a failure after all replacements, but before commit.
 (d/'late.guest').write_text((d/'install.guest').read_text().replace('    step=complete','    step=late\n    return 1'))
 (d/'main.guest').write_text("""export PATH=/proc/boot:/bin
set -x
echo BEGIN_TEST
pidin -p pidin arg
pidin -p mm-ipod arg
test -b /dev/hd0 || { ls /dev; exit 2; }
ls /fs/sda0 || exit 4
mount
p=/dev/shmem/cphud_fixture
cp /proc/boot/check "$p.check" && chmod 755 "$p.check" || exit 5
"$p.check"
bin=/fs/sda0/opt/conn/bin/carplay/mm-ipod
cfg=/fs/sda0/var/opt/conn/carplay/iap2_Wifi.cfg
mkdir -p /fs/sda0/opt/conn/bin/carplay /fs/sda0/var/opt/conn/carplay || exit 6
echo stock > "$bin"
echo original > "$cfg"
for f in config mm-ipod-wrapper.sh VERSION; do echo deployed > "$p.$f"; done
( umask 077; set -C; cat /proc/boot/hud.guest > "$p.libnbt_carplay_hud.so" ) || exit 13
cp /proc/boot/waze.guest "$p.cphud-waze" || exit 14
mount -ur /fs/sda0 || exit 7
"$p.check"
ksh -c "$(cat /proc/boot/install.guest)" && exit 8
test "$("$p.check")" = RO && test "$(cat "$bin")" = stock || exit 9
echo EXPECTED_COPY_FAILURE_RO
cp /proc/boot/hg.guest "$p.cphud-hg" || exit 15
ksh -c "$(cat /proc/boot/late.guest)" && exit 16
test "$("$p.check")" = RO && test "$(cat "$bin")" = stock && test "$(cat "$cfg")" = original && test ! -f "$bin.real" || exit 17
echo LATE_FAILURE_RO
for op in install update uninstall; do
  ksh -c "$(cat /proc/boot/$op.guest)" || exit 10
  test "$("$p.check")" = RO || exit 11
  echo "VERIFIED_RO $op"
  if test "$op" = install; then
    dst=/fs/sda0/opt/aa-cp
    "$dst/cphud-waze" --selftest && "$dst/cphud-hg" --selftest || exit 20
    LD_PRELOAD="$dst/libnbt_carplay_hud.so" NBT_CARPLAY_SELFTEST=1 /proc/boot/check || exit 21
  fi
done
test "$(cat "$bin")" = stock && test "$(cat "$cfg")" = original && echo QNX_TEST_PASS
""")
 log=base.parent.parent/'build/windows-installer'
 log.mkdir(exist_ok=True)
 (d/'check').write_bytes((base/'check.arm').read_bytes())
 result=subprocess.run(['sh',str(d/'run.sh'),str(d/'check'),'8.5'],text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,
 env={**os.environ,'QEMU_TIMEOUT':'68','QEMU_RUN_SECS':'53','QEMU_KEEP_LOG':str(log/'boot.log')})
 print(result.stdout)
 (log/'qnx.log').write_text(result.stdout)
 if 'GUEST_EXIT=0' not in result.stdout or 'CPHUD_END RO late ok ok' not in result.stdout or 'CPHUD_END RO copy-cphud-hg ok ok' not in result.stdout or '\nQNX_TEST_PASS\n' not in result.stdout: raise SystemExit(1)
