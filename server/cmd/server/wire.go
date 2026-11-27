//go:build wireinject

package main

import (
	"context"

	"github.com/google/wire"

	appwire "mobturret/server/internal/wire"
)

func initializeApp(ctx context.Context) (*appwire.App, func(), error) {
	wire.Build(appwire.ServerSet)
	return nil, nil, nil
}
