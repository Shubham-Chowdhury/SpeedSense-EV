# ════════════════════════════════════════════════════════════════
# send_to_esp.py — SpeedSense Laptop Side v4.1
# FIXES:
#  - Only sends speed=0 once per transition (not as heartbeat)
#  - Heartbeat only re-sends positive speeds
#  - Confirmed speed sent immediately even at first detection
# ════════════════════════════════════════════════════════════════

from ultralytics import YOLO
import cv2
import numpy as np
import requests
from collections import deque, Counter
import time
import threading

# ── Config ──────────────────────────────────────────────────────
MODEL_PATH   = r'D:\ESP\best.pt'
ESP32_IP     = 'http://10.56.156.131'  # your ESP32 IP from OLED
CONFIDENCE   = 0.60
BUFFER_SIZE  = 15
CONFIRM      = 8
CAMERA_ID    = 0

CLASS_NAMES = {0: 'speed_30', 1: 'speed_40', 2: 'speed_50', 3: 'speed_70'}
SPEED_VALS  = {0: 30, 1: 40, 2: 50, 3: 70}
COLORS = {
    'speed_30': (0,   0,   255),
    'speed_40': (0,   130, 255),
    'speed_50': (0,   210, 255),
    'speed_70': (0,   220,   0),
    'no_sign':  (100, 100, 100),
}

print("Loading YOLO model...")
model = YOLO(MODEL_PATH)
print("Model loaded. Classes:", model.names)

# ── State ────────────────────────────────────────────────────────
buffer         = deque(maxlen=BUFFER_SIZE)
last_sent_spd  = -1       # last speed actually sent to ESP32
last_send_t    = 0.0
send_lock      = threading.Lock()

# ── Send to ESP32 ────────────────────────────────────────────────
# KEY FIX:
#  - speed > 0: send immediately on change OR after 5s heartbeat
#  - speed = 0: send ONLY ONCE when transitioning from non-zero
#               do NOT re-send 0 as heartbeat (stops ESP32 resetting)

def send_speed(speed_val: int, confidence: float):
    global last_sent_spd, last_send_t
    now = time.time()

    with send_lock:
        changed = (speed_val != last_sent_spd)

        # For speed=0: only send once on transition, no heartbeat
        # For speed>0: send on change OR heartbeat every 5s
        if speed_val == 0:
            if not changed:
                return  # already sent 0, don't repeat
        else:
            stale = (now - last_send_t) > 5.0
            if not changed and not stale:
                return

        _speed = speed_val
        _conf  = confidence

    def _do_send():
        global last_sent_spd, last_send_t
        try:
            r = requests.post(
                ESP32_IP + '/speed',
                json={
                    'speed':      _speed,
                    'source':     'camera',
                    'confidence': round(_conf, 3)
                },
                timeout=2.0
            )
            if r.status_code == 200:
                with send_lock:
                    last_sent_spd = _speed
                    last_send_t   = time.time()
                tag = f"{_speed} km/h" if _speed > 0 else "no sign"
                print(f"[SENT] {tag}  conf={_conf*100:.1f}%  → ESP32 ✓")
            else:
                print(f"[SEND] ESP32 returned HTTP {r.status_code}")
        except requests.exceptions.ConnectionError:
            print(f"[SEND] Cannot reach ESP32 at {ESP32_IP}")
            print("[SEND] Check: same Wi-Fi? Correct IP? ESP32 powered?")
        except requests.exceptions.Timeout:
            print("[SEND] ESP32 timed out")
        except Exception as exc:
            print(f"[SEND] Error: {exc}")

    threading.Thread(target=_do_send, daemon=True).start()


# ── Test connection on startup ───────────────────────────────────
print(f"\nTesting connection to ESP32 at {ESP32_IP}...")
try:
    r = requests.get(ESP32_IP + '/ping', timeout=3)
    if r.status_code == 200:
        print(f"ESP32 reachable ✓")
    else:
        print(f"ESP32 responded with {r.status_code}")
except Exception as e:
    print(f"WARNING: Cannot reach ESP32 — {e}")
    print("Camera will open, but speeds won't send until ESP32 is reachable")

# ── Open camera ─────────────────────────────────────────────────
cap = cv2.VideoCapture(CAMERA_ID)
cap.set(cv2.CAP_PROP_FRAME_WIDTH,  1280)
cap.set(cv2.CAP_PROP_FRAME_HEIGHT,  720)

if not cap.isOpened():
    print(f"ERROR: Cannot open camera {CAMERA_ID}")
    print("Try changing CAMERA_ID = 1")
    exit(1)

print(f"\nCamera open.")
print("Q = quit   R = reset buffer   S = screenshot\n")

frame_n       = 0
fps_t         = time.time()
fps           = 0.0
screenshot_n  = 0
confirmed_cls = 'no_sign'
confirmed_spd = 0

while True:
    ret, frame = cap.read()
    if not ret:
        time.sleep(0.05)
        continue

    frame_n += 1
    if frame_n % 15 == 0:
        now   = time.time()
        fps   = 15.0 / max(now - fps_t, 1e-6)
        fps_t = now

    # ── YOLO inference ───────────────────────────────────────────
    results   = model(frame, conf=CONFIDENCE, verbose=False)[0]
    best_cls  = 'no_sign'
    best_conf = 0.0
    best_box  = None

    if len(results.boxes) > 0:
        confs     = results.boxes.conf.cpu().numpy()
        best_i    = int(np.argmax(confs))
        best_conf = float(confs[best_i])
        cls_id    = int(results.boxes.cls[best_i].cpu())
        best_cls  = CLASS_NAMES.get(cls_id, 'no_sign')
        best_box  = results.boxes.xyxy[best_i].cpu().numpy()

    # ── Majority voting ──────────────────────────────────────────
    buffer.append(best_cls)
    voted_cls   = 'no_sign'
    voted_count = 0
    if len(buffer) >= 3:
        top         = Counter(buffer).most_common(1)[0]
        voted_cls   = top[0]
        voted_count = top[1]

    if voted_count >= CONFIRM:
        confirmed_cls = voted_cls
        if voted_cls != 'no_sign':
            rev           = [k for k, v in CLASS_NAMES.items() if v == voted_cls]
            confirmed_spd = SPEED_VALS.get(rev[0], 0) if rev else 0
        else:
            confirmed_spd = 0
    else:
        confirmed_cls = 'no_sign'
        confirmed_spd = 0

    # ── Send to ESP32 ────────────────────────────────────────────
    send_speed(confirmed_spd, best_conf)

    # ── Draw bounding box ────────────────────────────────────────
    if best_box is not None and best_cls != 'no_sign':
        x1, y1, x2, y2 = map(int, best_box)
        col = COLORS[best_cls]
        cv2.rectangle(frame, (x1, y1), (x2, y2), col, 2)
        tag = best_cls.replace('_', ' ').upper() + f'  {best_conf*100:.0f}%'
        cv2.rectangle(frame, (x1, y1-26), (x2, y1), col, -1)
        cv2.putText(frame, tag, (x1+5, y1-8),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.55, (0,0,0), 2)

    # ── HUD ──────────────────────────────────────────────────────
    h, w = frame.shape[:2]
    cv2.rectangle(frame, (0, 0), (w, 90), (10, 10, 10), -1)
    col = COLORS.get(confirmed_cls, (255, 255, 255))

    if confirmed_cls != 'no_sign':
        label = confirmed_cls.replace('_', ' ').upper()
        cv2.putText(frame, label, (10, 62),
                    cv2.FONT_HERSHEY_SIMPLEX, 1.7, col, 3)
        cv2.putText(frame, f'{best_conf*100:.1f}%', (w-150, 62),
                    cv2.FONT_HERSHEY_SIMPLEX, 1.1, col, 2)
        cv2.rectangle(frame, (3, 3), (w-3, h-3), col, 5)
    else:
        label = f'Scanning...  ({voted_count}/{CONFIRM} frames)'
        cv2.putText(frame, label, (10, 60),
                    cv2.FONT_HERSHEY_SIMPLEX, 1.0, (120, 120, 120), 2)

    sent_tag = f"{last_sent_spd} km/h" if last_sent_spd > 0 else "no sign"
    status = (f'FPS:{fps:.1f}  raw:{best_cls}  conf:{best_conf*100:.0f}%'
              f'  buf:{voted_count}/{BUFFER_SIZE}  last_sent:{sent_tag}')
    cv2.putText(frame, status, (10, 108),
                cv2.FONT_HERSHEY_SIMPLEX, 0.42, (60, 160, 60), 1)

    cv2.imshow('SpeedSense  —  Q:quit  R:reset  S:screenshot', frame)

    key = cv2.waitKey(1) & 0xFF
    if key in (ord('q'), 27):
        break
    elif key == ord('r'):
        buffer.clear()
        confirmed_cls = 'no_sign'
        confirmed_spd = 0
        with send_lock:
            last_sent_spd = -1
        print("[RESET] Buffer cleared")
    elif key == ord('s'):
        screenshot_n += 1
        fname = f'D:\\ESP\\screenshot_{screenshot_n}.jpg'
        cv2.imwrite(fname, frame)
        print(f"[SCREENSHOT] Saved: {fname}")

cap.release()
cv2.destroyAllWindows()
print("Done.")
