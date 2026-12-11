#include "app/PrivateFiles.h"

#include <QFile>

namespace PrivateFiles {

void keepOwnerOnly(const QString &path, bool directory)
{
    if (path.isEmpty())
        return;
    const QFileDevice::Permissions owner =
        directory ? QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                  : QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    QFile::setPermissions(path, owner);
}

} // namespace PrivateFiles
