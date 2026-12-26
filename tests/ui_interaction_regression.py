#!/usr/bin/env python3
"""HID interaction regression: swipes, tiny jitter, repeated same-point taps.
Run with no desktop app owning HID; uses firmware `dbg swipe/tap/page` commands.
"""
import json, os, sys, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from hid_flash import HidLink

def line(obj, until=None, timeout=2.0):
    h=HidLink(); h.buf.clear(); h.write((json.dumps(obj)+"\n").encode()); end=time.time()+timeout; r=None
    try:
        while time.time()<end:
            m=h.read_line(.2)
            if m and (until is None or m.get("t")==until): r=m; break
    finally: h.close()
    return r

def fire(obj):
    h=HidLink(); h.write((json.dumps(obj)+"\n").encode()); h.close()

def page():
    r=line({"t":"dbg","cmd":"page"},"page_dbg",1.5)
    return r.get("page") if r else None

def goto(p):
    r=line({"t":"ctl","id":f"it-goto{p}","act":"goto","page":p},"ctl_ack",2)
    time.sleep(.7)

def swipe(x1,x2,ms=320):
    fire({"t":"dbg","cmd":"swipe","x1":x1,"y1":85,"x2":x2,"y2":85,"ms":ms}); time.sleep(ms/1000+.55)

def tap(x,y,ms=60):
    fire({"t":"dbg","cmd":"tap","x":x,"y":y,"ms":ms}); time.sleep(.30)

settings=Path(os.environ.get("APPDATA",""))/"usbhub-desktop"/"settings.json"
try:
    s=json.loads(settings.read_text(encoding="utf-8-sig")); mask=int(s.get("pages",0x7ff)); order=[p for p in s.get("pageOrder",list(range(11))) if mask>>p & 1]
except Exception as e:
    print("settings warning",e); order=[0,1,2,3,5,8]

assert 8 in order, f"page8 not visible in order {order}"
idx=order.index(8); prev=order[idx-1] if idx>0 else None; nxt=order[idx+1] if idx+1<len(order) else None
assert prev is not None, "need previous visible page for swipe test"
goto(8); assert page()==8
swipe(100,460); p=page(); assert p==prev, f"right swipe expected {prev}, got {p}"; print("PASS swipe right ->",p)
swipe(460,100); assert page()==8, f"left swipe back expected 8, got {page()}"; print("PASS swipe left ->8")
# tiny jitter within 8px dead-zone must not flip the page
swipe(282,287,400); assert page()==8, f"tiny horizontal jitter moved page: {page()}"; print("PASS <=5px jitter keeps page8")
# repeated taps at same spot on a stable page must not change page
for i in range(10): tap(450,90)
assert page()==8, f"repeated taps on whale changed page: {page()}"; print("PASS 10 repeated same-point taps keep page8")
# repeated taps on a page-switching card: first changes page, repeats must not chain-teleport
goto(1); seen=[]
for i in range(10):
    tap(80,95); seen.append(page())
assert seen[0]==2 and all(x==2 for x in seen[1:]), f"repeated taps teleported: {seen}"; print("PASS 10 repeated card taps stay page2, sequence:",seen)
# rapid alternating swipes remain one page per gesture
goto(8); seq=[]
for i in range(4):
    swipe(100,460,280); seq.append(page()); swipe(460,100,280); seq.append(page())
assert seq==[prev,8,prev,8,prev,8,prev,8], f"rapid swipe sequence wrong: {seq}"; print("PASS rapid swipe sequence",seq)
# momentum/fling: short fast flick flips page, short slow drag snaps back
if prev is not None:
    goto(8); swipe(100,200,180)   # 100px in ~180ms
    assert page()==prev, f"short fast flick should flip to {prev}, got {page()}"; print("PASS short fast flick flips")
    goto(8); swipe(100,200,300)   # same 100px distance but slow
    assert page()==8, f"slow short drag should snap back to 8, got {page()}"; print("PASS slow short drag snaps back")
    goto(8); swipe(100,260,200)   # 160px in ~200ms, below old W/3 distance but high velocity
    assert page()==prev, f"fast 160px drag should flip to {prev}, got {page()}"; print("PASS fast medium drag flips")
    goto(8)
# boundary: last page forward must stay (no bounce/teleport); first page backward must stay
first, last = order[0], order[-1]
goto(last); swipe(460,100,300)
assert page()==last, f"last page forward should stay {last}, got {page()}"; print("PASS last-page forward swipe stays",last)
goto(last); swipe(100,460,300)
assert page()==order[-2], f"last page previous swipe expected {order[-2]}, got {page()}"; print("PASS last-page previous swipe ->",order[-2])
goto(first); swipe(100,460,300)
assert page()==first, f"first page backward should stay {first}, got {page()}"; print("PASS first-page backward swipe stays",first)
goto(8)
# restore page8
swipe(100,460) if page()==8 else None
if page()!=8: goto(8)
print("ALL INTERACTION REGRESSION CHECKS PASSED")
