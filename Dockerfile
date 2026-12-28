FROM node:22-bookworm-slim

ENV DEBIAN_FRONTEND=noninteractive \
    NODE_ENV=production \
    DANTE_NO_SELF_UPDATE=1 \
    PORT=3000

# Solo dipendenze effettivamente usate dal container non privilegiato (avahi-browse in sola lettura).
# ptp4l, PipeWire, WirePlumber, ALSA e iproute2 vanno eseguiti sull'host Linux.
RUN apt-get update && apt-get install -y --no-install-recommends \
    avahi-utils \
    ca-certificates \
  && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY package.json ./
RUN npm install --no-audit --no-fund

COPY . .
RUN npm run build && mkdir -p /app/.data && chown -R node:node /app

# Tutte le porte utilizzate (> 1024) e la discovery UDP/mDNS funzionano senza privilegi root
USER node

EXPOSE 3000

CMD ["node", "server.ts"]
