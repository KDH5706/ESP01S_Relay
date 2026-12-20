#pragma once

// A config transaction uses the projected state, not the old stored value.
// Changing inching mode de-energizes the output after the save.
inline bool restoreStateForConfig(bool state, bool oldInch, bool newInch) {
    return state && !newInch && oldInch == newInch;
}

// Reset commit ordering: verified temporary file already exists. Never remove
// the only known-good backup, and never perform fallible cleanup after commit.
template<class FS, class ValidatePrimary>
bool commitReset(FS& fs, ValidatePrimary validPrimary) {
    if (fs.exists("/config.bak") &&
        (!validPrimary() || !fs.remove("/config.bak"))) return false;
    return fs.rename("/config.tmp", "/config.json");
}
