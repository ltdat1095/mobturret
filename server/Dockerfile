FROM golang:1.27-alpine AS build
WORKDIR /src
COPY go.mod go.sum ./
RUN go mod download
COPY . .
RUN CGO_ENABLED=0 go build -trimpath -o /out/server ./cmd/server

FROM alpine:3.22
WORKDIR /app
COPY --from=build /out/server /app/server
# The JWT key is mounted at runtime (./server/secrets -> /app/secrets), never baked in.
EXPOSE 8080
ENTRYPOINT ["/app/server"]
