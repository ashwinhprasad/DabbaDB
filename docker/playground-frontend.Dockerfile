# docker/playground-frontend.Dockerfile
#
# Vite dev server for the playground UI. Source is bind-mounted at /app by
# docker-compose; node_modules lives in a named volume, never on the host.
FROM node:22-slim

WORKDIR /app

# Install dependencies at image build time so the first start is fast; the volume
# mounted over /app/node_modules is seeded from this on first use.
COPY package.json package-lock.json* ./
RUN npm install

COPY . .

EXPOSE 5173
CMD ["sh", "-c", "npm install && npm run dev -- --host 0.0.0.0 --port 5173"]
