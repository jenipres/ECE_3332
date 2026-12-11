"""Change preferred foreign language for English speech in Live Auto mode."""
import json
from urllib.request import Request, urlopen
LANGUAGES={"1":("es","Spanish"),"2":("ru","Russian"),"3":("zh","Mandarin Chinese"),
           "4":("ja","Japanese"),"5":("fr","French"),"6":("de","German"),
           "7":("ko","Korean"),"8":("it","Italian"),"9":("pt","Portuguese"),
           "10":("ar","Arabic"),"11":("hi","Hindi")}
print("\nULTRON LIVE AUTO — English response language selection")
print("Foreign speech always translates to English. When you speak English, Ultron uses the last detected partner language, or this default.")
for k,(code,label) in LANGUAGES.items():print(f" [{k}] {label} ({code})")
chosen=input("Select a number or enter another supported language code: ").strip().lower()
code=LANGUAGES[chosen][0] if chosen in LANGUAGES else chosen
if not code:raise SystemExit("No change")
body=json.dumps({"target_language":code}).encode()
try:
    r=Request("http://127.0.0.1:5000/live/config",data=body,
              headers={"Content-Type":"application/json"},method="POST")
    with urlopen(r,timeout=8) as response:
        print("Server response:",response.read().decode())
except Exception as exc:
    print("Failed to configure target:",exc)
    print("Start the Ultron Python server first; check IP/port 5000.")
