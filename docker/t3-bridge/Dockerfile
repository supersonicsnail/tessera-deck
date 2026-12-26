# Tessera's T3 bridge for a home server (docs/WIFI.md, "The Zima server"). Built by .github/workflows/t3-bridge.yml
# for linux/amd64 and linux/arm64. Build from the repository root:
#   docker build -f docker/t3-bridge/Dockerfile -t tessera-t3-bridge .
# Nothing secret is in the image: the setup line and the T3 sign-in live in the /data volume.
FROM node:22-bookworm-slim AS renderer
WORKDIR /renderer
COPY host/t3_render/package*.json ./
RUN npm ci --ignore-scripts
COPY host/t3_render/render.mjs ./

FROM python:3.12-slim-bookworm
RUN apt-get update && apt-get install -y --no-install-recommends chromium fonts-dejavu-core && rm -rf /var/lib/apt/lists/*
COPY --from=renderer /usr/local/bin/node /usr/local/bin/node
COPY --from=renderer /renderer /app/host/t3_render

ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1 TESSERA_DATA=/data TESSERA_HOST_DIR=/app/host

# Only the pinned packages the bridge imports, with the hashes from the host's lock file.
COPY host/requirements.lock /tmp/requirements.lock
COPY docker/t3-bridge/pick_requirements.py /tmp/pick_requirements.py
RUN python /tmp/pick_requirements.py /tmp/requirements.lock cryptography cffi pycparser pyserial websockets > /tmp/bridge.txt \
    && pip install --no-cache-dir --require-hashes --only-binary=:all: -r /tmp/bridge.txt \
    && rm /tmp/requirements.lock /tmp/pick_requirements.py /tmp/bridge.txt

COPY host/account_service.py host/config_store.py host/import_review.py host/key_grid.py host/noise_link.py host/panel_link.py \
     host/panel_serial.py host/platform_support.py host/program_name.py host/secrets_store.py host/substitution.py \
     host/t3_link.py host/t3_service.py /app/host/
COPY host/platform_windows/__init__.py host/platform_windows/files.py host/platform_windows/labels.py /app/host/platform_windows/
COPY docker/t3-bridge/bridge.py /app/bridge.py

RUN useradd --system --uid 10001 --home-dir /data bridge && mkdir -p /data && chown bridge /data \
    && python -c "import sys; sys.path.insert(0, '/app/host'); sys.path.insert(0, '/app'); import bridge"
USER bridge
VOLUME /data
# The sign-in callback (only while `sign-in` runs).
EXPOSE 3781
ENTRYPOINT ["python", "/app/bridge.py"]
CMD ["run"]

LABEL org.opencontainers.image.title="Tessera T3 bridge" \
      org.opencontainers.image.description="Shows your T3 Code threads on a Tessera panel over Wi-Fi" \
      org.opencontainers.image.source="https://github.com/supersonicsnail/tessera-deck" \
      org.opencontainers.image.licenses="MIT"
