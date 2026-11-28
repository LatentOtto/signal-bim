import sys, os, json, time, glob, pickle, threading, collections, socket
import numpy as np, cv2, mediapipe as mp
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from urllib.parse import urlparse, parse_qs

DATA, MODEL, PORT = "data", "model.pkl", 8000
# Default camera: the Mosaico MJPEG stream. CAM=0 switches back to the laptop webcam.
CAM = os.environ.get("CAM", f"http://{os.environ.get('MOSAICO_IP', '10.196.86.223')}/stream")
CAM = int(CAM) if CAM.isdigit() else CAM
CAM_ROTATE = int(os.environ.get("CAM_ROTATE", "0"))   # 0/90/180/270 if the Mosaico camera is mounted sideways
_ROT = {90: cv2.ROTATE_90_CLOCKWISE, 180: cv2.ROTATE_180, 270: cv2.ROTATE_90_COUNTERCLOCKWISE}
HIGH, MED, HOLD = 0.80, 0.50, 8
PHRASES = {
    "HELP": "I need help, please.", "PAIN": "I am in pain.", "WATER": "Can I have some water?",
    "TOILET": "Where is the toilet?", "YES": "Yes.", "NO": "No.",
    "REPEAT": "Can you repeat that, please?", "THANKYOU": "Thank you.",
}
H = mp.solutions.hands
DRAW = mp.solutions.drawing_utils

def features(res):
    slots = {"Left": np.zeros(63), "Right": np.zeros(63)}
    for lm, hd in zip(res.multi_hand_landmarks, res.multi_handedness):
        pts = np.array([[p.x, p.y, p.z] for p in lm.landmark])
        pts -= pts[0]
        s = np.max(np.linalg.norm(pts[:, :2], axis=1)) or 1.0
        slots[hd.classification[0].label] = (pts / s).flatten()
    return np.concatenate([slots["Left"], slots["Right"]])

def frames():
    cap = cv2.VideoCapture(CAM)
    print(f"Camera: {CAM}")
    with H.Hands(max_num_hands=2, min_detection_confidence=0.6, min_tracking_confidence=0.5) as h:
        while True:
            ok, f = cap.read()
            if not ok:
                if isinstance(CAM, int): break
                print("Camera stream lost; reconnecting..."); cap.release(); time.sleep(1)
                cap = cv2.VideoCapture(CAM); continue
            if CAM_ROTATE in _ROT: f = cv2.rotate(f, _ROT[CAM_ROTATE])
            f = cv2.flip(f, 1)
            res = h.process(cv2.cvtColor(f, cv2.COLOR_BGR2RGB))
            for lm in (res.multi_hand_landmarks or []):
                DRAW.draw_landmarks(f, lm, H.HAND_CONNECTIONS)
            yield f, res
            if cv2.waitKey(1) & 0xFF == ord("q"): break
    cap.release(); cv2.destroyAllWindows()

def show(f, text, color=(255, 255, 255)):
    cv2.putText(f, text, (10, 40), cv2.FONT_HERSHEY_SIMPLEX, 1, color, 2)
    cv2.imshow("sign", f)

# ---------- collect ----------
def collect(label, signer, n=60):
    os.makedirs(DATA, exist_ok=True)
    out, start, i = [], time.time(), 0
    for f, res in frames():
        wait = 3 - (time.time() - start)
        if wait > 0:
            show(f, f"Get ready: {label} in {wait:.0f}")
        elif res.multi_hand_landmarks:
            i += 1
            if i % 2 == 0: out.append(features(res))
            show(f, f"{label}: {len(out)}/{n}  (move a little)", (0, 255, 0))
        else:
            show(f, "No hand", (0, 0, 255))
        if len(out) >= n: break
    path = f"{DATA}/{label.upper()}__{signer}__{int(time.time())}.npy"
    np.save(path, np.array(out)); print("saved", path, len(out))

# ---------- train ----------
def train():
    from sklearn.ensemble import RandomForestClassifier as RF
    from sklearn.metrics import classification_report
    X, y, g = [], [], []
    for p in glob.glob(f"{DATA}/*.npy"):
        label, signer, _ = os.path.basename(p)[:-4].split("__")
        a = np.load(p); X.append(a); y += [label] * len(a); g += [signer] * len(a)
    X, y, g = np.vstack(X), np.array(y), np.array(g)
    signers = sorted(set(g))
    if len(signers) > 1:
        pred = np.empty_like(y)
        for s in signers:
            m = RF(n_estimators=200, random_state=0).fit(X[g != s], y[g != s])
            pred[g == s] = m.predict(X[g == s])
            print(f"held-out signer {s}: {(pred[g == s] == y[g == s]).mean():.0%}")
        print(classification_report(y, pred))
    m = RF(n_estimators=300, random_state=0).fit(X, y)
    pickle.dump(m, open(MODEL, "wb")); print("saved", MODEL, "classes:", list(m.classes_))

# ---------- run + server ----------
STATE = {"seq": 0, "sign": "", "phrase": "Ready", "conf": 0.0, "level": "idle", "candidates": []}
LOCK = threading.Lock()

import subprocess
SPEAK = os.environ.get("SPEAK", "1") == "1"   # set SPEAK=0 once Agora speaks on the Mosaico
# Speak on the Mosaico speaker (UDP audio link) unless SPEAK_ON=laptop.
SPEAK_ON = os.environ.get("SPEAK_ON", "mosaico")
MOSAICO_IP = os.environ.get("MOSAICO_IP", "10.196.86.223")
SAY_ON_MOSAICO = r"C:\signal-mosaico\projects\signal\tools\voice\say_on_mosaico.py"
BRIDGE_URL = os.environ.get("BRIDGE_URL", "http://127.0.0.1:8765/speak")
CAPTION_TTL = 10.0   # seconds a caption stays on the Mosaico after the last update
def speak_via_bridge(text):
    """Agora agent speaks on the Mosaico (bridge.py). Returns False if the bridge is down."""
    import urllib.request
    try:
        req = urllib.request.Request(BRIDGE_URL, data=json.dumps({"text": text}).encode(),
                                     headers={"Content-Type": "application/json"})
        return json.loads(urllib.request.urlopen(req, timeout=3).read()).get("ok", False)
    except Exception:
        return False
def speak(text):
    if not SPEAK: return
    if SPEAK_ON == "mosaico":
        threading.Thread(target=_speak_mosaico, args=(text,), daemon=True).start()
        return
    t = text.replace("'", "''")

    subprocess.Popen(["powershell", "-NoProfile", "-Command",
        f"Add-Type -AssemblyName System.Speech; (New-Object System.Speech.Synthesis.SpeechSynthesizer).Speak('{t}')"],
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

def _speak_mosaico(text):
    if speak_via_bridge(text): return
    subprocess.Popen([sys.executable, SAY_ON_MOSAICO, text, "--device", MOSAICO_IP],
                     creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

CAPTION = {"text": "", "ts": 0.0}

def publish(sign, conf, candidates=()):
    level = "high" if conf >= HIGH else "medium" if conf >= MED else "low"
    phrase = PHRASES.get(sign, sign.title())
    if level == "medium": phrase = f"Did you mean: {phrase}"
    if level == "low": phrase = "Not sure. Please sign again."
    with LOCK:
        STATE.update(seq=STATE["seq"] + 1, sign=sign, phrase=phrase, conf=round(float(conf), 2),
                     level=level, candidates=list(candidates), ts=time.time())
    print(STATE)
    if level == "high": speak(phrase)

class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        u = urlparse(self.path)
        if u.path == "/test":  # fake a sign: /test?sign=HELP&conf=0.95
            q = parse_qs(u.query)
            publish(q.get("sign", ["HELP"])[0].upper(), float(q.get("conf", ["0.95"])[0]))
        elif u.path != "/latest":
            self.send_response(404); self.end_headers(); return
        with LOCK:
            fresh = time.time() - CAPTION["ts"] < CAPTION_TTL
            body = json.dumps({**STATE, "caption": CAPTION["text"] if fresh else ""}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers(); self.wfile.write(body)
    def do_POST(self):  # bridge.py -> {"text": ..., "final": bool}
        if urlparse(self.path).path != "/caption":
            self.send_response(404); self.end_headers(); return
        n = int(self.headers.get("Content-Length", 0))
        try: text = str(json.loads(self.rfile.read(n) or b"{}").get("text", ""))[:150]
        except ValueError: text = ""
        with LOCK: CAPTION.update(text=text, ts=time.time())
        self.send_response(204); self.end_headers()
    def log_message(self, *a): pass

def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try: s.connect(("8.8.8.8", 80)); return s.getsockname()[0]
    finally: s.close()

def serve():
    threading.Thread(target=ThreadingHTTPServer(("0.0.0.0", PORT), Handler).serve_forever, daemon=True).start()
    print(f"Mosaico should poll: http://{lan_ip()}:{PORT}/latest")

def run():
    serve()
    m = pickle.load(open(MODEL, "rb")); cls = m.classes_
    hist, last, armed = collections.deque(maxlen=HOLD), None, True
    for f, res in frames():
        if not res.multi_hand_landmarks:
            hist.clear(); armed = True; show(f, "No hand"); continue
        hist.append(m.predict_proba([features(res)])[0])
        if len(hist) < HOLD: show(f, "..."); continue
        avg = np.mean(hist, axis=0); order = np.argsort(avg)[::-1]
        sign, conf = cls[order[0]], avg[order[0]]
        show(f, f"{sign} {conf:.0%}", (0, 255, 0) if conf >= HIGH else (0, 255, 255) if conf >= MED else (0, 0, 255))
        if sign == "NONE": armed = True; continue
        if armed or sign != last:
            publish(sign, conf, [[cls[i], round(float(avg[i]), 2)] for i in order[:3]])
            last, armed = sign, False; hist.clear()

if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else "run"
    if cmd == "collect": collect(sys.argv[2], sys.argv[3])
    elif cmd == "train": train()
    elif cmd == "serve": serve(); input("Fake-sign server running. Enter to stop.\n")
    else: run()