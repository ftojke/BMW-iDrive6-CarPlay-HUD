"""Check the packaged EXE off-screen and offline. Requires Python with Pillow."""
import ctypes as ct
from ctypes import wintypes as w
import os, subprocess, tempfile, time, shutil, pathlib, sys
u=ct.WinDLL('user32')
u.SetProcessDPIAware()
g=ct.WinDLL('gdi32')
u.GetDlgItem.argtypes=[w.HWND,ct.c_int]
u.GetDlgItem.restype=w.HWND
u.GetWindowTextW.argtypes=[w.HWND,w.LPWSTR,ct.c_int]
u.GetWindowThreadProcessId.argtypes=[w.HWND,ct.POINTER(w.DWORD)]
u.GetClassNameW.argtypes=[w.HWND,w.LPWSTR,ct.c_int]
u.PostMessageW.argtypes=[w.HWND,w.UINT,w.WPARAM,w.LPARAM]
u.GetClientRect.argtypes=[w.HWND,ct.POINTER(w.RECT)]
u.GetWindowRect.argtypes=[w.HWND,ct.POINTER(w.RECT)]
u.MapWindowPoints.argtypes=[w.HWND,w.HWND,ct.POINTER(w.RECT),w.UINT]
u.PrintWindow.argtypes=[w.HWND,w.HDC,w.UINT]
u.SetWindowPos.argtypes=[w.HWND,w.HWND,ct.c_int,ct.c_int,ct.c_int,ct.c_int,w.UINT]
u.UpdateWindow.argtypes=[w.HWND]
g.CreateCompatibleDC.argtypes=[w.HDC]
g.CreateCompatibleDC.restype=w.HDC
g.CreateDIBSection.argtypes=[w.HDC,ct.c_void_p,w.UINT,ct.POINTER(ct.c_void_p),w.HANDLE,w.DWORD]
g.CreateDIBSection.restype=w.HBITMAP
g.SelectObject.argtypes=[w.HDC,w.HANDLE]
g.SelectObject.restype=w.HANDLE
g.DeleteObject.argtypes=[w.HANDLE]
g.DeleteDC.argtypes=[w.HDC]

main_buttons={
 11:'Check version',12:'Download logs',17:'Test in RAM',13:'Install / Update',14:'Uninstall',
 24:'Back up system',25:'Compare with backup',23:'Additional diagnostics',15:'Open folder',16:'Licenses',
}

def check_render(h, path):
 from PIL import Image
 # Keep the test window outside the virtual desktop, without activating it.
 assert u.SetWindowPos(h,None,u.GetSystemMetrics(76)-4096,u.GetSystemMetrics(77)-4096,0,0,0x55)
 u.UpdateWindow(h)
 time.sleep(.15)
 r=w.RECT()
 assert u.GetClientRect(h,ct.byref(r))
 width,height=r.right,r.bottom
 data=ct.c_void_p()
 header=(ct.c_int32*11)(40,width,-height,1|(32<<16))
 dc=g.CreateCompatibleDC(None)
 bitmap=g.CreateDIBSection(dc,ct.byref(header),0,ct.byref(data),None,0)
 assert dc and bitmap
 old=g.SelectObject(dc,bitmap)
 try:
  assert u.PrintWindow(h,dc,1), 'PrintWindow failed'
  g.GdiFlush()
  img=Image.frombytes('RGB',(width,height),ct.string_at(data,width*height*4),'raw','BGRX')
 finally:
  g.SelectObject(dc,old)
  g.DeleteObject(bitmap)
  g.DeleteDC(dc)
 if path:img.save(path)
 blank=[]
 for n in main_buttons:
  child=u.GetDlgItem(h,n)
  assert u.GetWindowRect(child,ct.byref(r))
  u.MapWindowPoints(None,h,ct.byref(r),2)
  # Ignore the frame. A label must have visible strokes inside the button.
  x,y=r.left,r.top
  pad=max(4,round(width*5/672))
  interior=img.crop((x+pad,y+pad,r.right-pad,r.bottom-pad)).convert('L')
  hist=interior.histogram()
  lo,hi=interior.getextrema()
  count=min(sum(hist[:(lo+hi)//2]),sum(hist[(lo+hi)//2:]))
  print(text(child), 'contrast',hi-lo,'pixels',count)
  if hi-lo<75 or count<35:blank.append(text(child))
 assert not blank, 'Blank buttons: '+str(blank)
def text(h,api=u.GetWindowTextW):
 buf=ct.create_unicode_buffer(256)
 api(h,buf,256)
 return buf.value
with tempfile.TemporaryDirectory(prefix='HUD smoke ') as temp:
 target=pathlib.Path(temp)/'CarPlay HUD.exe'
 shutil.copyfile(sys.argv[1],target)
 info=subprocess.STARTUPINFO()
 info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
 info.wShowWindow=subprocess.SW_HIDE
 env={**os.environ,'PATH':os.path.join(os.environ['SystemRoot'],'System32'),'LOCALAPPDATA':temp}
 proc=subprocess.Popen([str(target)],cwd=temp,env=env,startupinfo=info)
 windows=[]
 @ct.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
 def find(h,ctx):
  pid=w.DWORD()
  u.GetWindowThreadProcessId(h,ct.byref(pid))
  if pid.value==proc.pid and text(h,u.GetClassNameW)=='CarPlayHUDWin':
   windows.append(h)
  return True
 try:
  for attempt in range(100):
   u.EnumWindows(find,0)
   if proc.poll() is not None:raise AssertionError(proc.returncode)
   if windows and u.GetDlgItem(windows[-1],16):break
   time.sleep(0.1)
  assert windows,'No installer window'
  h=windows[-1]
  labels=[text(u.GetDlgItem(h,n)) for n in main_buttons]
  print(text(h),labels)
  assert labels==list(main_buttons.values())
  check_render(h,sys.argv[2] if len(sys.argv)>2 else None)
  assert (pathlib.Path(temp)/'CarPlay HUD'/'Installer').is_dir()
  u.PostMessageW(h,0x10,0,0)
  assert proc.wait(timeout=8)==0
  print('PASS isolated EXE startup and close')
 finally:
  if proc.poll() is None:
   proc.terminate()
   proc.wait(timeout=8)
