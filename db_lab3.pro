QT += core sql
QT -= gui

TEMPLATE = app
TARGET = migrator
CONFIG += console c++17
CONFIG -= app_bundle debug_and_release debug_and_release_target
DESTDIR = $$OUT_PWD

SOURCES += main.cpp

DISTFILES += \
    $$files($$PWD/migrations/*.sql) \
    tests/004_failure.sql \
    README.md \
    testDB.db

!equals(PWD, $$OUT_PWD) {
    CONFIG += file_copies
    migration_files.files = $$files($$PWD/migrations/*.sql)
    migration_files.path = $$OUT_PWD/migrations
    COPIES += migration_files
}
