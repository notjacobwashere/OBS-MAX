// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QString>
#include <filesystem>

class OBSApp;

namespace OBSMax::Storage {
void connectLibrary(OBSApp &app);
void initialSelection(OBSApp &app);
bool shared();
bool studioInputUIEnabled();
bool companion();
QString recoveryFolder();
bool protectProfile(const std::filesystem::path &path);
QString readScene(const QString &path);
QString beginScene(const QString &path);
void protectScene(const QString &path);
QString sceneDestination(const QString &path);
void savedScene(const QString &path);
bool usingRecovery();
} // namespace OBSMax::Storage
