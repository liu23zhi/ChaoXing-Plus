package api

import (
	"testing"

	"github.com/itihey/tikuAdapter/internal/entity"
	"github.com/itihey/tikuAdapter/internal/service"
	"gorm.io/gorm"
)

const d04Profile = "legacy"

func d04NativeTarget(_ *testing.T, db *gorm.DB) d04Target {
	return d04Target{
		store: service.AgreementStore{DB: db},
		head:  entity.AgreementHead{ID: 1},
	}
}
