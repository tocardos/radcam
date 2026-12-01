#!/usr/bin/env python3
# Receives: snapshot_path score
# Sends push notification via ntfy.sh or similar
import sys, requests, pathlib

NTFY_TOPIC = "https://ntfy.sh/your_private_topic"

snapshot_path = sys.argv[1]
score         = float(sys.argv[2])

img_bytes = pathlib.Path(snapshot_path).read_bytes() if snapshot_path else None

headers = {
    "Title":    f"Person detected ({score:.0%} confidence)",
    "Priority": "high",
    "Tags":     "warning,person",
}

if img_bytes:
    # attach snapshot inline
    requests.post(NTFY_TOPIC, data=img_bytes,
                  headers={**headers,
                           "Filename": pathlib.Path(snapshot_path).name})
else:
    requests.post(NTFY_TOPIC, data="Radar triggered, no person confirmed",
                  headers=headers)
