"""Noise_NNpsk0_25519_ChaChaPoly_SHA512 for the Wi-Fi link (docs/WIFI.md). The host is always the initiator.

The same protocol as esp/main/link/noise.c; tests/test_wifi_link.py checks the two against each other.
"""
from __future__ import annotations

import hashlib
import hmac
import os
import struct

from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

PROTOCOL_NAME = b'Noise_NNpsk0_25519_ChaChaPoly_SHA512'
TAG_LEN = 16
MSG_LEN = 32 + TAG_LEN
MAX_NONCE = 2 ** 64 - 1


class NoiseError(Exception):
    """A handshake or message that does not verify: the session must end."""


def _hmac(key: bytes, data: bytes) -> bytes:
    return hmac.new(key, data, hashlib.sha512).digest()


def _hkdf(ck: bytes, ikm: bytes, count: int) -> list[bytes]:
    temp = _hmac(ck, ikm)
    out, previous = [], b''
    for index in range(1, count + 1):
        previous = _hmac(temp, previous + bytes([index]))
        out.append(previous)
    return out


def _nonce(n: int) -> bytes:
    return b'\0\0\0\0' + struct.pack('<Q', n)


class CipherState:
    def __init__(self, key: bytes):
        self.aead = ChaCha20Poly1305(key)
        self.n = 0

    def encrypt(self, plain: bytes, ad: bytes = b'') -> bytes:
        if self.n >= MAX_NONCE:
            raise NoiseError('nonce exhausted')
        out = self.aead.encrypt(_nonce(self.n), plain, ad)
        self.n += 1
        return out

    def decrypt(self, data: bytes, ad: bytes = b'') -> bytes:
        try:
            plain = self.aead.decrypt(_nonce(self.n), data, ad)
        except Exception:
            raise NoiseError('message does not verify') from None
        self.n += 1
        return plain


class Initiator:
    """Two steps: message1() for the panel, then finish(message 2) gives (send, receive) ciphers."""

    def __init__(self, psk: bytes, prologue: bytes, ephemeral: bytes | None = None):
        if len(psk) != 32:
            raise ValueError('the key must be 32 bytes')
        self.h = PROTOCOL_NAME.ljust(64, b'\0')
        self.ck = self.h
        self.k: bytes | None = None
        self.n = 0
        self._mix_hash(prologue)
        self._mix_key_and_hash(psk)
        self.e = X25519PrivateKey.from_private_bytes(ephemeral) if ephemeral else X25519PrivateKey.generate()
        self.e_public = self.e.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)

    def _mix_hash(self, data: bytes) -> None:
        self.h = hashlib.sha512(self.h + data).digest()

    def _mix_key(self, ikm: bytes) -> None:
        self.ck, k = _hkdf(self.ck, ikm, 2)
        self.k, self.n = k[:32], 0

    def _mix_key_and_hash(self, ikm: bytes) -> None:
        self.ck, h, k = _hkdf(self.ck, ikm, 3)
        self._mix_hash(h)
        self.k, self.n = k[:32], 0

    def message1(self) -> bytes:
        self._mix_hash(self.e_public)
        self._mix_key(self.e_public)
        tag = ChaCha20Poly1305(self.k).encrypt(_nonce(self.n), b'', self.h)
        self.n += 1
        self._mix_hash(tag)
        return self.e_public + tag

    def finish(self, message2: bytes) -> tuple[CipherState, CipherState]:
        if len(message2) != MSG_LEN:
            raise NoiseError('the panel answered with the wrong length')
        remote, tag = message2[:32], message2[32:]
        self._mix_hash(remote)
        self._mix_key(remote)
        shared = self.e.exchange(X25519PublicKey.from_public_bytes(remote)) if any(remote) else b'\0' * 32
        if not any(shared):
            raise NoiseError('the panel sent a weak key')
        self._mix_key(shared)
        try:
            ChaCha20Poly1305(self.k).decrypt(_nonce(self.n), tag, self.h)
        except Exception:
            raise NoiseError('the panel does not know this key') from None
        self._mix_hash(tag)
        first, second = _hkdf(self.ck, b'', 2)
        return CipherState(first[:32]), CipherState(second[:32])


def new_key() -> bytes:
    return os.urandom(32)


def new_device_id() -> bytes:
    return os.urandom(8)
