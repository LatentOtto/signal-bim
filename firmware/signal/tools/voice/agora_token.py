"""Minimal Agora AccessToken2 ("007") builder for RTC + RTM.

Ported from AgoraIO/Tools DynamicKey/AgoraDynamicKey/python3/src
(AccessToken2.py, Packer.py, RtcTokenBuilder2.build_token_with_rtm), MIT licence.
"""
import base64
import hmac
import secrets
import struct
import time
import zlib
from hashlib import sha256

SERVICE_RTC, SERVICE_RTM = 1, 2
RTC_JOIN, RTC_PUB_AUDIO, RTC_PUB_VIDEO, RTC_PUB_DATA = 1, 2, 3, 4
RTM_LOGIN = 1


def _u16(x: int) -> bytes:
    return struct.pack("<H", x)


def _u32(x: int) -> bytes:
    return struct.pack("<I", x)


def _str(s) -> bytes:
    b = s.encode("utf-8") if isinstance(s, str) else s
    return _u16(len(b)) + b


def _privs(p: dict) -> bytes:
    return _u16(len(p)) + b"".join(_u16(k) + _u32(v) for k, v in sorted(p.items()))


def build_rtc_rtm_token(app_id: str, app_cert: str, channel: str, account: str,
                        expire_s: int = 86400) -> str:
    """Publisher RTC token for (channel, account) plus RTM login for account.
    account is the uid as a decimal string (e.g. "1000")."""
    issue_ts = int(time.time())
    salt = secrets.SystemRandom().randint(1, 99999999)
    rtc_uid = b"" if account in ("", "0") else account.encode()
    rtc = _u16(SERVICE_RTC) + _privs({RTC_JOIN: expire_s, RTC_PUB_AUDIO: expire_s,
                                      RTC_PUB_VIDEO: expire_s, RTC_PUB_DATA: expire_s})
    rtc += _str(channel) + _str(rtc_uid)
    rtm = _u16(SERVICE_RTM) + _privs({RTM_LOGIN: expire_s}) + _str(account)
    info = _str(app_id) + _u32(issue_ts) + _u32(expire_s) + _u32(salt) + _u16(2) + rtc + rtm
    signing = hmac.new(_u32(issue_ts), app_cert.encode(), sha256).digest()
    signing = hmac.new(_u32(salt), signing, sha256).digest()
    signature = hmac.new(signing, info, sha256).digest()
    return "007" + base64.b64encode(zlib.compress(_str(signature) + info)).decode()
