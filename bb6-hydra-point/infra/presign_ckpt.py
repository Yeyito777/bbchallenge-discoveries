#!/usr/bin/env python3
"""Presign PUT and GET URLs for a hydra checkpoint pool (engine/bench/ckpt_store.py `urls:` store), so a box can
store checkpoints with curl and no credentials of its own. Signed with the caller's long-term key (SigV4 query
signing, standard library only); URLs live at most 7 days (the SigV4 limit).

  secrets run -a AWS_EXOCORTEX_ACCESS_KEY_ID -a AWS_EXOCORTEX_SECRET_ACCESS_KEY -- \
      presign_ckpt.py RUN NOBJ OUT.json [HOURS]      keys: obj/000000 .. obj/<NOBJ-1>, manifest-A, manifest-B

The key is read from the environment only (`aws configure` is disabled on our machines). OUT.json is written with
mode 600 and nothing but a count is printed: every URL in it is a bearer permission to write or read one object
until it expires. Copy it only to our own run box, and delete it after the run.
"""
import datetime, hashlib, hmac, json, os, sys, urllib.parse

BUCKET, REGION = "bbch-hydra-ckpt-ACCOUNT", "eu-north-1"


def s3path(key):
    """pool objects spread over 16 key prefixes: one prefix tops out near 3.5-4.4 GB/s of PUTs (engine LOG,
    2026-11-09); same mapping as engine/bench/ckpt_store.py"""
    if key.startswith("obj/"):
        i = int(key[4:]); return "obj/%x/%06d" % (i % 16, i)
    return key


def cfg(field):
    for name in ("AWS_EXOCORTEX_" + field, "AWS_" + field):
        if os.environ.get(name):
            return os.environ[name]
    sys.exit("presign_ckpt.py: %s not in the environment (run under `secrets run`)" % field)


def presign(method, key, ak, sk, expires, now):
    host = "%s.s3.%s.amazonaws.com" % (BUCKET, REGION)
    amz = now.strftime("%Y%m%dT%H%M%SZ"); day = now.strftime("%Y%m%d")
    scope = "%s/%s/s3/aws4_request" % (day, REGION)
    q = {"X-Amz-Algorithm": "AWS4-HMAC-SHA256", "X-Amz-Credential": "%s/%s" % (ak, scope), "X-Amz-Date": amz,
         "X-Amz-Expires": str(expires), "X-Amz-SignedHeaders": "host"}
    path = "/" + urllib.parse.quote(key, safe="/~")
    qs = "&".join("%s=%s" % (urllib.parse.quote(k, safe="~"), urllib.parse.quote(v, safe="~")) for k, v in sorted(q.items()))
    creq = "\n".join([method, path, qs, "host:" + host + "\n", "host", "UNSIGNED-PAYLOAD"])
    sts = "\n".join(["AWS4-HMAC-SHA256", amz, scope, hashlib.sha256(creq.encode()).hexdigest()])
    k = ("AWS4" + sk).encode()
    for part in (day, REGION, "s3", "aws4_request"):
        k = hmac.new(k, part.encode(), hashlib.sha256).digest()
    sig = hmac.new(k, sts.encode(), hashlib.sha256).hexdigest()
    return "https://%s%s?%s&X-Amz-Signature=%s" % (host, path, qs, sig)


if __name__ == "__main__":
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    run, nobj, outp = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    hours = float(sys.argv[4]) if len(sys.argv) > 4 else 168
    expires = int(min(hours * 3600, 7 * 86400))
    ak, sk = cfg("ACCESS_KEY_ID"), cfg("SECRET_ACCESS_KEY")
    now = datetime.datetime.now(datetime.timezone.utc)
    keys = ["obj/%06d" % i for i in range(nobj)] + ["manifest-A", "manifest-B"]
    out = {k: {"put": presign("PUT", "%s/%s" % (run, s3path(k)), ak, sk, expires, now),
               "get": presign("GET", "%s/%s" % (run, s3path(k)), ak, sk, expires, now)} for k in keys}
    fd = os.open(outp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        json.dump(out, f)
    print("%d keys presigned under %s/, valid %.1f h" % (len(keys), run, expires / 3600))
