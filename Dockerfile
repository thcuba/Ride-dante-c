FROM node:22-bookworm-slim

ENV DEBIAN_FRONTEND=noninteractive \
    NODE_ENV=production \
    DANTE_NO_SELF_UPDATE=1 \
    PORT=3000

# Nessun pacchetto di rete aggiuntivo: la discovery mDNS del server Node usa la query
# multicast raw RFC-6762 su 224.0.0.251:5353 (nessun avahi-daemon/avahi-browse richiesto);
# il controller C++ usa il core mDNSResponder 379.27.1 embedded in-process.
# ptp4l, PipeWire, WirePlumber, ALSA e iproute2 vanno eseguiti sull'host Linux.
# ca-certificates resta per eventuali download HTTPS (update/curl) del processo Node.
RUN apt-get update && apt-get install -y --no-install-recommends \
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
