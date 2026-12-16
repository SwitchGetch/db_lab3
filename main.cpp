#include <QCoreApplication>
#include <QCommandLineParser>
#include <QCommandLineOption>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTextStream>
#include <QStringList>
#include <QVariant>
#include <cstdio>

static void execute(const QSqlDatabase &db, const QString &sql)
{
    QSqlQuery query(db);
    if (!query.exec(sql))
        throw QString("%1\nSQL: %2").arg(query.lastError().text(), sql);
}

static int readVersion(const QSqlDatabase &db)
{
    QSqlQuery query(db);
    if (!query.exec("SELECT 1 FROM sqlite_master "
                    "WHERE type = 'table' AND name = 'schema_version'"))
        throw query.lastError().text();

    if (!query.next())
        return 0;

    if (!query.exec("SELECT version FROM schema_version WHERE id = 1"))
        throw query.lastError().text();
    if (!query.next())
        throw QString("Missing version record in schema_version.");

    bool ok = false;
    int version = query.value(0).toInt(&ok);
    if (!ok || version < 0 || query.value(0).isNull())
        throw QString("Invalid database version.");
    return version;
}

static QMap<int, QString> findMigrations(const QString &path)
{
    QDir dir(path);
    if (!dir.exists() || !dir.isReadable())
        throw QString("Cannot read migration directory: %1").arg(path);

    QMap<int, QString> migrations;
    QRegularExpression pattern("^([0-9]+)(?:_.+)?\\.sql$");
    const QStringList files = dir.entryList(QStringList{"*.sql"}, QDir::Files);

    for (const QString &file : files) {
        auto match = pattern.match(file);
        bool ok = false;
        int version = match.captured(1).toInt(&ok);
        if (!match.hasMatch() || !ok || version <= 0)
            throw QString("Invalid migration filename: %1").arg(file);
        if (migrations.contains(version))
            throw QString("Duplicate migration version: %1").arg(version);
        migrations.insert(version, dir.absoluteFilePath(file));
    }

    int expected = 0;
    for (auto it = migrations.cbegin(); it != migrations.cend(); ++it) {
        ++expected;
        if (it.key() != expected)
            throw QString("Missing migration version: %1").arg(expected);
    }
    return migrations;
}

static QStringList splitSql(const QString &sql)
{
    QStringList statements;
    QString statement;
    QChar quote;
    bool lineComment = false;
    bool blockComment = false;

    for (decltype(sql.size()) i = 0; i < sql.size(); ++i) {
        QChar c = sql.at(i);
        QChar next = i + 1 < sql.size() ? sql.at(i + 1) : QChar();

        if (lineComment) {
            if (c == '\n' || c == '\r') {
                lineComment = false;
                statement += c;
            }
        } else if (blockComment) {
            if (c == '*' && next == '/') {
                blockComment = false;
                ++i;
            }
        } else if (!quote.isNull()) {
            statement += c;
            if (c == quote) {
                if (quote != ']' && next == quote) {
                    statement += next;
                    ++i;
                } else {
                    quote = QChar();
                }
            }
        } else if (c == '-' && next == '-') {
            lineComment = true;
            statement += ' ';
            ++i;
        } else if (c == '/' && next == '*') {
            blockComment = true;
            statement += ' ';
            ++i;
        } else if (c == '\'' || c == '"' || c == '`' || c == '[') {
            quote = c == '[' ? QChar(']') : c;
            statement += c;
        } else if (c == ';') {
            if (!statement.trimmed().isEmpty())
                statements.append(statement.trimmed());
            statement.clear();
        } else {
            statement += c;
        }
    }

    if (!quote.isNull() || blockComment)
        throw QString("Unclosed quote or block comment in SQL file.");
    if (!statement.trimmed().isEmpty())
        statements.append(statement.trimmed());
    return statements;
}

static void applyMigration(const QSqlDatabase &db, const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw QString("Cannot open migration: %1").arg(file.errorString());

    QString sql = QString::fromUtf8(file.readAll());
    if (file.error() != QFileDevice::NoError)
        throw QString("Cannot read migration: %1").arg(file.errorString());
    if (sql.startsWith(QChar(0xFEFF)))
        sql.remove(0, 1);

    const QStringList statements = splitSql(sql);
    if (statements.isEmpty())
        throw QString("Migration file is empty.");

    const QRegularExpression allowed(
        "^(CREATE|ALTER|DROP|INSERT|UPDATE|DELETE|REPLACE|SELECT|WITH)\\b",
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression trigger(
        "^CREATE\\s+(?:(?:TEMP|TEMPORARY)\\s+)?TRIGGER\\b",
        QRegularExpression::CaseInsensitiveOption);

    for (const QString &statement : statements) {
        if (trigger.match(statement).hasMatch())
            throw QString("CREATE TRIGGER is not supported by this SQL splitter.");
        if (!allowed.match(statement).hasMatch())
            throw QString("Unsupported migration statement: %1").arg(statement);
        execute(db, statement);
    }
}

static void migrate(const QSqlDatabase &db, const QMap<int, QString> &migrations,
                    int target, QTextStream &out)
{
    while (true) {
        execute(db, "BEGIN IMMEDIATE");
        int current = -1;
        QString path;

        try {
            current = readVersion(db);
            if (target < current)
                throw QString("Downgrade is not supported: %1 -> %2.")
                    .arg(current).arg(target);

            if (target == current) {
                execute(db, "COMMIT");
                out << "Database version: " << current << '\n';
                return;
            }

            const int next = current + 1;
            path = migrations.value(next);
            if (path.isEmpty())
                throw QString("Missing migration: %1").arg(next);

            if (current == 0) {
                execute(db, "CREATE TABLE IF NOT EXISTS schema_version ("
                            "id INTEGER PRIMARY KEY CHECK (id = 1), "
                            "version INTEGER NOT NULL "
                            "CHECK (typeof(version) = 'integer' AND version >= 0))");
                execute(db, "INSERT OR IGNORE INTO schema_version (id, version) "
                            "VALUES (1, 0)");
            }

            applyMigration(db, path);

            {
                QSqlQuery query(db);
                if (!query.prepare("UPDATE schema_version SET version = ? "
                                   "WHERE id = 1 AND version = ?"))
                    throw query.lastError().text();
                query.addBindValue(next);
                query.addBindValue(current);
                if (!query.exec())
                    throw query.lastError().text();
                if (query.numRowsAffected() != 1)
                    throw QString("Failed to update the version record.");
            }

            execute(db, "COMMIT");
            out << "Applied: " << QFileInfo(path).fileName()
                << " (" << current << " -> " << next << ")\n";
            out.flush();
        } catch (const QString &error) {
            QSqlQuery rollback(db);
            rollback.exec("ROLLBACK");
            if (!path.isEmpty())
                throw QString("Migration %1 failed; transaction not committed.\n%2")
                    .arg(QFileInfo(path).fileName(), error);
            throw;
        }
    }
}

static QString defaultMigrationPath()
{
    const QString local = QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("migrations");
    if (QDir(local).exists())
        return local;
    return QDir::current().absoluteFilePath("migrations");
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName("migrator");
    QTextStream out(stdout);
    QTextStream err(stderr);

    QCommandLineParser parser;
    parser.setApplicationDescription("SQLite database migrator. Without --target, "
                                     "migrates to the latest available version.");
    const auto helpOption = parser.addHelpOption();
    const QCommandLineOption dbOption(QStringList{"d", "db"}, "Path to an existing SQLite database.", "file");
    const QCommandLineOption versionOption("version", "Print the current database version.");
    const QCommandLineOption targetOption(QStringList{"t", "target"}, "Target database version.", "number");
    const QCommandLineOption migrationsOption(QStringList{"m", "migrations"},
                                             "Directory containing SQL migrations.", "directory");
    parser.addOptions({dbOption, versionOption, targetOption, migrationsOption});

    try {
        if (!parser.parse(app.arguments()))
            throw parser.errorText();
        if (parser.isSet(helpOption)) {
            out << parser.helpText();
            return 0;
        }
        if (!parser.positionalArguments().isEmpty())
            throw QString("Unexpected positional arguments. Use --help.");
        if (!parser.isSet(dbOption) || parser.value(dbOption).isEmpty())
            throw QString("Specify a database using --db <file>.");
        if (parser.isSet(versionOption) && parser.isSet(targetOption))
            throw QString("--version and --target cannot be used together.");

        QFileInfo databaseFile(parser.value(dbOption));
        if (!databaseFile.isFile())
            throw QString("Database file not found: %1").arg(databaseFile.absoluteFilePath());

        QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE");
        db.setDatabaseName(databaseFile.absoluteFilePath());
        if (parser.isSet(versionOption))
            db.setConnectOptions("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=5000");
        else
            db.setConnectOptions("QSQLITE_BUSY_TIMEOUT=5000");
        if (!db.open())
            throw db.lastError().text();

        if (parser.isSet(versionOption)) {
            out << readVersion(db) << '\n';
            return 0;
        }

        execute(db, "PRAGMA foreign_keys = ON");
        const QString path = parser.isSet(migrationsOption)
            ? parser.value(migrationsOption) : defaultMigrationPath();
        if (path.isEmpty())
            throw QString("Migration directory cannot be empty.");
        const auto migrations = findMigrations(path);
        int latest = migrations.isEmpty() ? 0 : migrations.lastKey();
        int target = latest;

        if (parser.isSet(targetOption)) {
            const QString value = parser.value(targetOption);
            bool ok = false;
            target = value.toInt(&ok);
            if (!ok || !QRegularExpression("^[0-9]+$").match(value).hasMatch())
                throw QString("Target version must be a non-negative integer.");
            if (target > latest)
                throw QString("Target version %1 is unavailable. Latest: %2.")
                    .arg(target).arg(latest);
        }

        migrate(db, migrations, target, out);
        return 0;
    } catch (const QString &error) {
        err << "Error: " << error << '\n';
        return 1;
    }
}
