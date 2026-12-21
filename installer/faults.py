"""Exercise the exact transaction in a disposable directory. No real mount command."""
from pathlib import Path
import tempfile,subprocess,os
script=Path(__file__).with_name('transaction.sh').read_text()
script=script.replace('@CARPLAY_GUARD@',(Path(__file__).parent/'guard/carplay.sh').read_text())
checks=0
def run(op, fail=0, special=''):
 global checks
 with tempfile.TemporaryDirectory() as temp:
  root=Path(temp)
  ram=root/'dev/shmem'
  apps=root/'fs/sda0/opt/aa-cp'
  bindir=apps.parent/'conn/bin/carplay'
  conf=root/'var/opt/conn/carplay'
  tools=root/'bin'
  for p in (ram,apps,bindir,conf,tools): p.mkdir(parents=True)
  def write(p,s):p.write_text(s);p.chmod(0o755)
  def exe(name,body):write(tools/name,"#!/bin/sh\n"+body+'\n')
  (root/'mode').write_text('RO\n')
  exe('sleep','exit 0')
  exe('slay','echo "$*" >> "$D/slay"')
  if special!='missing-pidin':
   exe('pidin',r'''test "$1" = -p && test "$3" = arg || exit 2
test "$SPECIAL" != failed-pidin || exit 8
test "$SPECIAL" != empty || exit 0
echo '     pid Arguments'
if test "$2" = pidin; then
 test "$SPECIAL" != no-self || exit 0
 echo '  2345 pidin -p pidin arg'
 exit 0
fi
case "$SPECIAL:$2" in
 bt:*|mixed:mm-ipod.real) echo "  1234 /opt/conn/bin/carplay/$2 -m /dev/ipod_bt -d iap2,config=iap2.cfg,ppsdir=/pps/services/multimedia/iap2_bt,probe" ;;
esac
case "$SPECIAL:$2" in
 unknown:mm-ipod) echo "  1234 /opt/conn/bin/carplay/$2 -a ???" ;;
 invalid:mm-ipod.real) echo "  bad data" ;;
 late-unknown:mm-ipod.real) if test -f "$D/slay"; then exit 2; fi ;;
 wifi:mm-ipod|real:mm-ipod.real|mixed:mm-ipod.real|late-wifi:mm-ipod.real)
  if test "$SPECIAL" != late-wifi || test -f "$D/slay"; then
   echo "  5591153 /opt/conn/bin/carplay/$2 -m /dev/ipod_wifi -d iap2,config=iap2_Wifi.cfg,ppsdir=/pps/services/multimedia/iap2_wifi,probe -t bt,path=/dev/carplayiap,type=wifi"
  fi ;;
esac
exit 0''')
  exe('mount',r'''echo "$1" >> "$D/mounts"
if test "$1" = -uw; then
 echo RW > "$D/mode"
 test "$SPECIAL" != badrw || exit 1
else
 case "$SPECIAL" in
   badro) exit 1 ;;
   lied) exit 0 ;;
   retry) if ! test -e "$D/retry"; then echo 1 > "$D/retry"; exit 1; fi ;;
 esac
 echo RO > "$D/mode"
fi''')
  if special=='sync':exe('sync','exit 1')
  for name in ['rm']: (tools/name).symlink_to('/bin/'+name)
  for name in ['mkdir','cp','mv','chmod','cat']:
   exe(name,r'''case "$0:$1" in */cat:*/mode|*/cat:*/count) exec /bin/cat "$@";; esac
test "$(/bin/cat "$D/mode")" = RW || exit 111
n=0
if test -f "$D/count"; then n=$(cat "$D/count"); fi
n=$((n+1)); echo "$n" > "$D/count"
echo "$n $0 $*" >> "$D/ops"
if test "$FAIL" = "$n"; then
 if test "$SPECIAL" = hup; then kill -HUP "$PPID"; fi
 case "$0" in */cp) for arg in "$@"; do :; done; echo partial > "$arg";; esac
 exit 9
fi
exec /bin/'''+name+' "$@"')
  write(ram/'cphud_fixture.check','#!/bin/sh\ncat "$D/mode"\n')
  main=bindir/'mm-ipod';real=bindir/'mm-ipod.real'
  cfg=conf/'iap2_Wifi.cfg';orig=conf/'iap2_Wifi.cfg.orig'
  files=['libnbt_carplay_hud.so','cphud-waze','cphud-hg','mm-ipod-wrapper.sh','VERSION']
  for f in files:write(ram/('cphud_fixture.'+f),'new')
  write(main,'stock');write(cfg,'stockcfg')
  if op!='install':
   write(real,'stock');write(main,'wrapper');write(orig,'stockcfg');write(cfg,'current')
   for f in files:write(apps/f,'old')
  else:write(ram/'cphud_fixture.config','current')
  def state():return {p:p.read_bytes() for p in [main,real,cfg,orig]+[apps/f for f in files] if p.exists()}
  before=state()
  text=script.replace('@OP@',op).replace('@TOKEN@','fixture')
  text=text.replace('PATH=/bin:/usr/bin:/sbin:/usr/sbin','PATH='+str(tools))
  for path in ('/fs/sda0','/dev/shmem','/var/opt'):text=text.replace(path,temp+path)
  assert 'PATH=/bin' not in text and 'mount -uw '+temp in text
  r=subprocess.run(['/bin/sh','-c',text],cwd=root,text=True,capture_output=True,env={'D':temp,'FAIL':str(fail),'SPECIAL':special},timeout=12)
  modes=(root/'mounts').read_text().splitlines() if (root/'mounts').exists() else []
  diag=(op,fail,special,r.returncode,r.stdout,r.stderr,modes)
  if special in blocked:
   marker='carplay-active' if special in ('wifi','real','mixed','late-wifi') else 'carplay-unknown'
   assert r.returncode and 'CPHUD_END UNCHANGED '+marker+' ok ok' in r.stdout,diag
   assert not modes and before==state() and not (ram/'cphud_install.lock').exists(),diag
   assert (root/'slay').exists()==special.startswith('late-'),diag
   checks+=1
   return
  assert 'mm-ipod' not in (root/'slay').read_text(),diag
  assert modes[0]=='-uw' and modes[-1]=='-ur',diag
  if special in ('lied','badro'):
   assert r.returncode and 'UNVERIFIED' in r.stdout and modes.count('-ur')==3,diag
  else:
   assert (root/'mode').read_text().strip()=='RO' and 'CPHUD_END RO' in r.stdout,diag
   if fail or special=='badrw':
    assert r.returncode and before==state(),diag
   elif special=='sync':assert r.returncode,diag
   else:
    assert not r.returncode and 'complete ok ok' in r.stdout,diag
    if op=='uninstall':
     assert state()=={main:b'stock',cfg:b'stockcfg'},diag
    else:
     assert real.read_bytes()==b'stock' and main.read_bytes()==b'new' and cfg.read_bytes()==b'current' and orig.read_bytes()==b'stockcfg',diag
     assert all((apps/f).read_bytes()==b'new' for f in files)
  assert not (ram/'cphud_install.lock').exists(),diag
  assert not list(root.rglob('*.old.fixture')) and not list(root.rglob('*.new.fixture')),diag
  checks+=1
  return int((root/'count').read_text()) if (root/'count').exists() else 0

blocked=('wifi','real','mixed','unknown','invalid','empty','missing-pidin','failed-pidin','no-self','late-wifi','late-unknown')
for op in ('install','update','uninstall'):
 for condition in blocked+('bt',):run(op,0,condition)
 total=run(op)
 for n in range(1,total+1):run(op,n)
 for problem in ('retry','lied','badro','badrw','sync'):run(op,0,problem)
 run(op,3,'hup')
 print(op,total,'injected single-operation failures passed',flush=True)
print('PASS',checks,'total scenarios')
