#pragma once
#include "DeviceSetup.h"

void configureRules(QWidget*, frondSync::SyncLibrary&, const QString&, SavedDevice);
void showRulePreview(QWidget*, DeviceConnection&, quint64, const QString&, int);
