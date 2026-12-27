#pragma once

#include "Misc/EngineVersionBase.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/MemoryReader.h"

// The engine restored these from the save envelope. Nested archives have no headers of their own.
// Share one immutable copy per load, including deferred script fields and offline inspection.
struct FCk_Snapshot_ArchiveVersions
{
    explicit FCk_Snapshot_ArchiveVersions(const FArchive& InArchive)
        : _Package{InArchive.UEVer()}
        , _Engine{InArchive.EngineVer()}
        , _Custom{InArchive.GetCustomVersions()}
    {}

    FPackageFileVersion _Package;
    FEngineVersionBase _Engine;
    FCustomVersionContainer _Custom;
};

namespace ck::snapshot
{
    // FArchiveProxy forwards custom version queries to its inner archive. Borrowing avoids copying
    // the whole registry into every reader and then into its proxy. Only used for loading.
    class FSnapshotReader final : public FMemoryReader
    {
    public:
        explicit FSnapshotReader(
            const TArray<uint8>& InBytes,
            const TSharedPtr<const FCk_Snapshot_ArchiveVersions>& InVersions)
            : FMemoryReader{InBytes, /*bIsPersistent=*/true}
            , _Versions{InVersions}
        {
            if (_Versions)
            {
                SetUEVer(_Versions->_Package);
                SetEngineVer(_Versions->_Engine);
            }
        }

        auto GetCustomVersions() const -> const FCustomVersionContainer& override
        {
            // An in-memory snapshot constructed directly by a caller has no envelope.
            return _Versions ? _Versions->_Custom : FMemoryReader::GetCustomVersions();
        }

    private:
        TSharedPtr<const FCk_Snapshot_ArchiveVersions> _Versions;
    };
}
