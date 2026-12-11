#include "fhdbmanager.h"
#include "logger.h"
#include <QSqlQuery>
#include <QSqlError>
#include <QSqlRecord>
#include <QDateTime>
#include <QDate>
#include <QDebug>

// Initialize static member
FHDBManager* FHDBManager::m_instance = nullptr;

namespace {
QString fhVersionSqlExpr()
{
    return QStringLiteral(
        "CASE "
        "WHEN version IS NULL OR TRIM(version) = '' THEN '' "
        "WHEN UPPER(TRIM(version)) IN ('BRAND','B','RESIDENTIAL','R') THEN 'BRAND' "
        "WHEN UPPER(TRIM(version)) IN ('HOSPITALITY','H') THEN 'HOSPITALITY' "
        "ELSE UPPER(TRIM(version)) "
        "END");
}
// Reuse the stored key for an existing Brand job so an older Residential
// history row keeps its original version and no duplicate job is created.
QString fhStoredVersionSql()
{
    return QStringLiteral(
        "COALESCE((SELECT version FROM fh_jobs WHERE job_number = :job_number "
        "AND drop_number = :drop_number AND year = :year AND month = :month "
        "AND %1 = :version "
        "ORDER BY (version = :version) DESC, updated_at DESC, id DESC LIMIT 1), :version)")
        .arg(fhVersionSqlExpr());
}
} // namespace

QString FHDBManager::normalizeVersion(const QString& version)
{
    const QString normalized = version.trimmed().toUpper();
    if (normalized == "B" || normalized == "R" || normalized == "RESIDENTIAL") {
        return "BRAND";
    }
    if (normalized == "H") {
        return "HOSPITALITY";
    }
    return normalized;
}

bool FHDBManager::isSupportedVersion(const QString& version)
{
    return version == "BRAND" || version == "HOSPITALITY";
}

FHDBManager::FHDBManager(QObject *parent)
    : QObject(parent)
    , m_dbManager(DatabaseManager::instance())
    , m_trackerModel(nullptr)
{
    if (m_dbManager && m_dbManager->isInitialized()) {
        initializeTables();
    }
}

FHDBManager::~FHDBManager()
{
    if (m_trackerModel) {
        delete m_trackerModel;
    }
}

FHDBManager* FHDBManager::instance()
{
    if (!m_instance) {
        m_instance = new FHDBManager();
    }
    return m_instance;
}

bool FHDBManager::initializeTables()
{
    if (!m_dbManager || !m_dbManager->isInitialized()) {
        Logger::instance().error("Database manager not initialized for FOUR HANDS");
        return false;
    }

    bool success = createTables();
    if (success) {
        // Create tracker model
        m_trackerModel = new QSqlTableModel(this, m_dbManager->getDatabase());
        m_trackerModel->setTable("fh_log");
        m_trackerModel->setEditStrategy(QSqlTableModel::OnManualSubmit);

        // Set headers
        m_trackerModel->setHeaderData(1, Qt::Horizontal, "JOB");
        m_trackerModel->setHeaderData(2, Qt::Horizontal, "DESCRIPTION");
        m_trackerModel->setHeaderData(3, Qt::Horizontal, "POSTAGE");
        m_trackerModel->setHeaderData(4, Qt::Horizontal, "COUNT");
        m_trackerModel->setHeaderData(5, Qt::Horizontal, "AVG RATE");
        m_trackerModel->setHeaderData(6, Qt::Horizontal, "CLASS");
        m_trackerModel->setHeaderData(7, Qt::Horizontal, "SHAPE");
        m_trackerModel->setHeaderData(8, Qt::Horizontal, "PERMIT");
        m_trackerModel->setHeaderData(9, Qt::Horizontal, "DATE");

        m_trackerModel->select();
        Logger::instance().info("FOUR HANDS tracker model initialized");
    }

    return success;
}

bool FHDBManager::createTables()
{
    QSqlQuery query(m_dbManager->getDatabase());

    // Create jobs table (identity: job_number + drop_number + year + month + version)
    if (!query.exec("CREATE TABLE IF NOT EXISTS fh_jobs ("
                    "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                    "job_number TEXT NOT NULL, "
                    "year TEXT NOT NULL, "
                    "month TEXT NOT NULL, "
                    "drop_number TEXT NOT NULL DEFAULT '1', "
                    "html_display_state INTEGER DEFAULT 0, "
                    "job_data_locked INTEGER DEFAULT 0, "
                    "postage_data_locked INTEGER DEFAULT 0, "
                    "postage TEXT DEFAULT '', "
                    "count TEXT DEFAULT '', "
                    "last_executed_script TEXT DEFAULT '', "
                    "version TEXT DEFAULT '', "
                    "created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP, "
                    "updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP, "
                    "UNIQUE(job_number, drop_number, year, month, version)"
                    ")")) {
        qDebug() << "Error creating fh_jobs table:" << query.lastError().text();
        Logger::instance().error("Failed to create fh_jobs table: " + query.lastError().text());
        return false;
    }

    auto tableHasColumn = [&](const QString& table, const QString& column) -> bool {
        QSqlQuery pragmaQuery(m_dbManager->getDatabase());
        if (!pragmaQuery.exec(QStringLiteral("PRAGMA table_info(%1)").arg(table))) {
            return false;
        }
        while (pragmaQuery.next()) {
            if (pragmaQuery.value("name").toString().compare(column, Qt::CaseInsensitive) == 0) {
                return true;
            }
        }
        return false;
    };

    auto hasDesiredUniqueKey = [&]() -> bool {
        QSqlQuery idxQuery(m_dbManager->getDatabase());
        if (!idxQuery.exec("PRAGMA index_list(fh_jobs)")) {
            return false;
        }
        while (idxQuery.next()) {
            const bool isUnique = idxQuery.value("unique").toInt() == 1;
            const QString idxName = idxQuery.value("name").toString();
            if (!isUnique || idxName.isEmpty()) {
                continue;
            }

            QSqlQuery infoQuery(m_dbManager->getDatabase());
            infoQuery.prepare("PRAGMA index_info(" + idxName + ")");
            if (!infoQuery.exec()) {
                continue;
            }

            QStringList cols;
            while (infoQuery.next()) {
                cols << infoQuery.value("name").toString().toLower();
            }
            const QStringList desired = {"job_number", "drop_number", "year", "month", "version"};
            if (cols == desired) {
                return true;
            }
        }
        return false;
    };

    const bool hasVersionColumn = tableHasColumn("fh_jobs", "version");
    const bool hasDesiredUnique = hasDesiredUniqueKey();

    if (!hasVersionColumn || !hasDesiredUnique) {
        Logger::instance().info("Migrating fh_jobs to UNIQUE(job_number, drop_number, year, month, version)");
        QSqlDatabase db = m_dbManager->getDatabase();
        if (!db.transaction()) {
            Logger::instance().error("Failed to start transaction for fh_jobs migration");
            return false;
        }
        QSqlQuery mq(db);
        const char* createNew =
            "CREATE TABLE fh_jobs_new ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT, "
            "job_number TEXT NOT NULL, "
            "year TEXT NOT NULL, "
            "month TEXT NOT NULL, "
            "drop_number TEXT NOT NULL DEFAULT '1', "
            "html_display_state INTEGER DEFAULT 0, "
            "job_data_locked INTEGER DEFAULT 0, "
            "postage_data_locked INTEGER DEFAULT 0, "
            "postage TEXT DEFAULT '', "
            "count TEXT DEFAULT '', "
            "last_executed_script TEXT DEFAULT '', "
            "version TEXT DEFAULT '', "
            "created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP, "
            "updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP, "
            "UNIQUE(job_number, drop_number, year, month, version))";
        if (!mq.exec(createNew)) {
            Logger::instance().error("Migration: failed to create fh_jobs_new: " + mq.lastError().text());
            db.rollback();
            return false;
        }
        const QString versionExpr = hasVersionColumn
            ? QStringLiteral("CASE WHEN UPPER(TRIM(version)) IN ('RESIDENTIAL','R') "
                             "THEN version ELSE %1 END").arg(fhVersionSqlExpr())
            : QStringLiteral("''");
        const char* copySql =
            "INSERT INTO fh_jobs_new "
            "(id,job_number,year,month,drop_number,html_display_state,job_data_locked,"
            "postage_data_locked,postage,count,last_executed_script,version,created_at,updated_at) "
            "SELECT id,job_number,year,month,"
            "CASE WHEN drop_number IS NULL OR drop_number='' THEN '1' ELSE drop_number END,"
            "html_display_state,job_data_locked,postage_data_locked,postage,count,"
            "last_executed_script,%1 AS version,created_at,updated_at FROM fh_jobs";
        if (!mq.exec(QString(copySql).arg(versionExpr))) {
            Logger::instance().error("Migration: copy failed: " + mq.lastError().text());
            db.rollback();
            return false;
        }
        if (!mq.exec("DROP TABLE fh_jobs")) {
            Logger::instance().error("Migration: drop failed: " + mq.lastError().text());
            db.rollback();
            return false;
        }
        if (!mq.exec("ALTER TABLE fh_jobs_new RENAME TO fh_jobs")) {
            Logger::instance().error("Migration: rename failed: " + mq.lastError().text());
            db.rollback();
            return false;
        }
        if (!db.commit()) {
            Logger::instance().error("Migration: commit failed");
            db.rollback();
            return false;
        }
        Logger::instance().info("fh_jobs migration completed successfully");
    }

    // Create log table
    if (!query.exec("CREATE TABLE IF NOT EXISTS fh_log ("
                    "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                    "job_number TEXT NOT NULL, "
                    "description TEXT NOT NULL, "
                    "postage TEXT NOT NULL, "
                    "count TEXT NOT NULL, "
                    "per_piece TEXT NOT NULL, "
                    "class TEXT NOT NULL, "
                    "shape TEXT NOT NULL, "
                    "permit TEXT NOT NULL, "
                    "date TEXT NOT NULL, "
                    "created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP"
                    ")")) {
        qDebug() << "Error creating fh_log table:" << query.lastError().text();
        Logger::instance().error("Failed to create fh_log table: " + query.lastError().text());
        return false;
    }

    Logger::instance().info("FOUR HANDS database tables created successfully");
    return true;
}

bool FHDBManager::saveJob(const QString& jobNumber, const QString& dropNumber, const QString& year, const QString& month,
                          const QString& version)
{
    if (!m_dbManager->isInitialized()) {
        qDebug() << "Database not initialized";
        Logger::instance().error("Database not initialized for FOUR HANDS saveJob");
        return false;
    }

    const QString normalizedJobNumber = jobNumber.trimmed();
    const QString normalizedDropNumber = dropNumber.trimmed().isEmpty() ? "1" : dropNumber.trimmed();
    const QString normalizedVersion = normalizeVersion(version);

    if (normalizedJobNumber.isEmpty()) {
        Logger::instance().warning("FOUR HANDS saveJob: refusing to save empty job number");
        return false;
    }
    if (!isSupportedVersion(normalizedVersion)) {
        Logger::instance().warning(QString("FOUR HANDS saveJob: refusing invalid version '%1' (expected BRAND/HOSPITALITY)")
                                       .arg(version));
        return false;
    }

    // Keep the existing normalization for Hospitality; Brand preserves historical keys.
    QSqlQuery normalizeQuery(m_dbManager->getDatabase());
    normalizeQuery.prepare(QStringLiteral(
                               "UPDATE fh_jobs SET version = :version "
                               "WHERE job_number = :job_number AND drop_number = :drop_number "
                               "AND year = :year AND month = :month "
                               "AND %1 = :version AND :version = 'HOSPITALITY' "
                               "AND COALESCE(version,'') != :version")
                               .arg(fhVersionSqlExpr()));
    normalizeQuery.bindValue(":version", normalizedVersion);
    normalizeQuery.bindValue(":job_number", normalizedJobNumber);
    normalizeQuery.bindValue(":drop_number", normalizedDropNumber);
    normalizeQuery.bindValue(":year", year);
    normalizeQuery.bindValue(":month", month);
    if (!m_dbManager->executeQuery(normalizeQuery)) {
        Logger::instance().error(QString("Failed to normalize legacy FOUR HANDS version before save: %1")
                                     .arg(normalizeQuery.lastError().text()));
        return false;
    }

    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare(QStringLiteral(
        "INSERT INTO fh_jobs (job_number, drop_number, year, month, version, created_at, updated_at) "
        "VALUES (:job_number, :drop_number, :year, :month, %1, :created_at, :updated_at) "
        "ON CONFLICT(job_number, drop_number, year, month, version) DO UPDATE SET "
        "updated_at = excluded.updated_at").arg(fhStoredVersionSql()));

    const QString currentTime = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
    query.bindValue(":job_number", normalizedJobNumber);
    query.bindValue(":drop_number", normalizedDropNumber);
    query.bindValue(":year", year);
    query.bindValue(":month", month);
    query.bindValue(":version", normalizedVersion);
    query.bindValue(":created_at", currentTime);
    query.bindValue(":updated_at", currentTime);

    if (!m_dbManager->executeQuery(query)) {
        Logger::instance().error(QString("Failed to UPSERT FOUR HANDS job: %1 drop %2 version %3 for %4/%5 - %6")
                                     .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month, query.lastError().text()));
        return false;
    }

    Logger::instance().info(QString("FOUR HANDS job saved: %1 drop %2 version %3 for %4/%5")
                                .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month));
    return true;
}

bool FHDBManager::loadJob(const QString& jobNumber, const QString& dropNumber, const QString& year, const QString& month,
                          const QString& version)
{
    if (!m_dbManager->isInitialized()) {
        qDebug() << "Database not initialized";
        Logger::instance().error("Database not initialized for FOUR HANDS loadJob");
        return false;
    }

    const QString normalizedJobNumber = jobNumber.trimmed();
    const QString normalizedDropNumber = dropNumber.trimmed().isEmpty() ? "1" : dropNumber.trimmed();
    const QString normalizedVersion = normalizeVersion(version);

    if (normalizedJobNumber.isEmpty()) {
        Logger::instance().warning("FOUR HANDS loadJob: empty job number");
        return false;
    }
    if (!isSupportedVersion(normalizedVersion)) {
        Logger::instance().warning(QString("FOUR HANDS loadJob: invalid version '%1' requested").arg(version));
        return false;
    }

    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare(QStringLiteral(
                      "SELECT 1 FROM fh_jobs "
                      "WHERE job_number = :job_number AND drop_number = :drop_number "
                      "AND year = :year AND month = :month "
                      "AND %1 = :version "
                      "ORDER BY (version = :version) DESC, updated_at DESC, id DESC LIMIT 1")
                      .arg(fhVersionSqlExpr()));
    query.bindValue(":job_number", normalizedJobNumber);
    query.bindValue(":drop_number", normalizedDropNumber);
    query.bindValue(":year", year);
    query.bindValue(":month", month);
    query.bindValue(":version", normalizedVersion);

    if (m_dbManager->executeQuery(query) && query.next()) {
        Logger::instance().info(QString("FOUR HANDS job loaded: %1 drop %2 version %3 for %4/%5")
                                    .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month));
        return true;
    }

    Logger::instance().warning(QString("No FOUR HANDS job found for %1 drop %2 version %3 %4/%5")
                                   .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month));
    return false;
}

bool FHDBManager::deleteJob(int year, int month)
{
    if (!m_dbManager->isInitialized()) {
        qDebug() << "Database not initialized";
        Logger::instance().error("Database not initialized for FOUR HANDS deleteJob");
        return false;
    }

    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare("DELETE FROM fh_jobs "
                  "WHERE year = :year AND month = :month");
    query.bindValue(":year", QString::number(year));
    query.bindValue(":month", QString("%1").arg(month, 2, 10, QChar('0')));

    bool success = m_dbManager->executeQuery(query);
    if (success) {
        Logger::instance().info(QString("FOUR HANDS job deleted for %1/%2").arg(QString::number(year), QString("%1").arg(month, 2, 10, QChar('0'))));
    } else {
        Logger::instance().error(QString("Failed to delete FOUR HANDS job for %1/%2").arg(QString::number(year), QString("%1").arg(month, 2, 10, QChar('0'))));
    }
    return success;
}

QList<QMap<QString, QString>> FHDBManager::getAllJobs()
{
    QList<QMap<QString, QString>> jobs;
    if (!m_dbManager->isInitialized()) {
        Logger::instance().warning("FH getAllJobs: Database not initialized");
        return jobs;
    }

    QSqlDatabase db = m_dbManager->getDatabase();

    auto columnExists = [&](const QString& table, const QString& column) -> bool {
        QSqlQuery q(db);
        q.prepare(QStringLiteral("PRAGMA table_info(%1)").arg(table));
        if (!q.exec()) return false;
        while (q.next()) {
            if (q.value(1).toString().compare(column, Qt::CaseInsensitive) == 0)
                return true;
        }
        return false;
    };

    const bool hasDropNumber = columnExists("fh_jobs", "drop_number");
    const bool hasVersion = columnExists("fh_jobs", "version");

    auto runQuery = [&](const QString& sql) -> int {
        QSqlQuery q(db);
        if (!q.exec(sql)) {
            Logger::instance().error("FH getAllJobs: SQL error - " + q.lastError().text());
            return -1;
        }
        int count = 0;
        while (q.next()) {
            const QString normalizedVersion = normalizeVersion(
                q.record().indexOf("version") >= 0 ? q.value("version").toString() : QString());
            if (!isSupportedVersion(normalizedVersion)) {
                continue;
            }

            QMap<QString, QString> job;
            job["job_number"] = q.value("job_number").toString();
            job["year"]       = q.value("year").toString();
            job["month"]      = q.value("month").toString();
            job["drop_number"] = q.record().indexOf("drop_number") >= 0
                ? q.value("drop_number").toString() : "1";
            job["version"] = normalizedVersion;
            const QString storedVersion = q.value("stored_version").toString().trimmed().toUpper();
            if (storedVersion == "RESIDENTIAL" || storedVersion == "R") {
                job["display_version"] = QStringLiteral("RESIDENTIAL");
            }
            jobs.append(job);
            ++count;
        }
        return count;
    };

    const QString versionExpr = hasVersion ? fhVersionSqlExpr() : "''";
    const QString storedVersionExpr = hasVersion ? "version" : "''";

    QString sqlWithDrop =
        QStringLiteral("SELECT job_number, year, month, drop_number, %1 AS version, %2 AS stored_version "
        "FROM fh_jobs "
        "WHERE job_number != '' "
        "AND %1 IN ('BRAND','HOSPITALITY') "
        "ORDER BY CAST(year AS INTEGER) DESC, "
        "CAST(month AS INTEGER) DESC, "
        "CAST(drop_number AS INTEGER) DESC, "
        "CASE %1 WHEN 'BRAND' THEN 0 WHEN 'HOSPITALITY' THEN 1 ELSE 2 END ASC, "
        "CAST(job_number AS INTEGER) DESC, "
        "updated_at DESC, "
        "job_number DESC")
        .arg(versionExpr, storedVersionExpr);

    QString sqlNoDrop =
        QStringLiteral("SELECT job_number, year, month, 1 AS drop_number, %1 AS version, %2 AS stored_version "
        "FROM fh_jobs "
        "WHERE job_number != '' "
        "AND %1 IN ('BRAND','HOSPITALITY') "
        "ORDER BY CAST(year AS INTEGER) DESC, "
        "CAST(month AS INTEGER) DESC, "
        "CASE %1 WHEN 'BRAND' THEN 0 WHEN 'HOSPITALITY' THEN 1 ELSE 2 END ASC, "
        "CAST(job_number AS INTEGER) DESC, "
        "updated_at DESC, "
        "job_number DESC")
        .arg(versionExpr, storedVersionExpr);

    int resultCount = -1;
    if (hasDropNumber) {
        resultCount = runQuery(sqlWithDrop);
        if (resultCount == 0) runQuery(sqlNoDrop);
    } else {
        resultCount = runQuery(sqlNoDrop);
        if (resultCount < 0) runQuery(sqlWithDrop);
    }

    Logger::instance().info(QString("FH getAllJobs: Retrieved %1 jobs").arg(jobs.size()));
    return jobs;
}

QSqlTableModel* FHDBManager::getTrackerModel()
{
    return m_trackerModel;
}

bool FHDBManager::addLogEntry(const QString& jobNumber, const QString& description,
                              const QString& postage, const QString& count,
                              const QString& perPiece, const QString& mailClass,
                              const QString& shape, const QString& permit,
                              const QString& date)
{
    if (!m_dbManager->isInitialized()) {
        Logger::instance().error("Database not initialized for FOUR HANDS addLogEntry");
        return false;
    }

    // FOUR HANDS behavior:
    // DESCRIPTION uniquely identifies the "job instance" (e.g., "FOUR HANDS D2").
    // When a job is edited and re-locked, we must UPDATE the existing entry instead of inserting a new row.
    // Therefore we match existing rows by (job_number, description) and update the most recent one.
    QSqlQuery query(m_dbManager->getDatabase());

    const QString brandPrefix = QStringLiteral("FOUR HANDS BD");
    const QString legacyDescription = description.startsWith(brandPrefix)
        ? QStringLiteral("FOUR HANDS RD") + description.mid(brandPrefix.size())
        : description;
    query.prepare("SELECT id, description FROM fh_log "
                  "WHERE job_number = :job_number AND description IN (:description, :legacy_description) "
                  "ORDER BY (description = :description) DESC, id DESC LIMIT 1");
    query.bindValue(":job_number", jobNumber);
    query.bindValue(":description", description);
    query.bindValue(":legacy_description", legacyDescription);

    if (!query.exec()) {
        Logger::instance().error("Failed to check existing FOUR HANDS log entry: " + query.lastError().text());
        return false;
    }

    bool success = false;
    if (query.next()) {
        int id = query.value(0).toInt();
        const QString storedDescription = query.value("description").toString();
        query.prepare("UPDATE fh_log SET "
                      "description = :description, postage = :postage, "
                      "count = :count, per_piece = :per_piece, class = :class, "
                      "shape = :shape, permit = :permit, date = :date "
                      "WHERE id = :id");

        query.bindValue(":id", id);
        query.bindValue(":description", storedDescription);
        query.bindValue(":postage", postage);
        query.bindValue(":count", count);
        query.bindValue(":per_piece", perPiece);
        query.bindValue(":class", mailClass);
        query.bindValue(":shape", shape);
        query.bindValue(":permit", permit);
        query.bindValue(":date", date);

        success = query.exec();
        if (!success) {
            Logger::instance().error(QString("Failed to update FOUR HANDS log entry: Job %1 - %2").arg(jobNumber, query.lastError().text()));
        }

        return success;
    }

    // No entry exists, insert new one
    query.prepare("INSERT INTO fh_log "
                  "(job_number, description, postage, count, per_piece, class, shape, permit, date) "
                  "VALUES (:job_number, :description, :postage, :count, :per_piece, :class, :shape, :permit, :date)");

    query.bindValue(":job_number", jobNumber);
    query.bindValue(":description", description);
    query.bindValue(":postage", postage);
    query.bindValue(":count", count);
    query.bindValue(":per_piece", perPiece);
    query.bindValue(":class", mailClass);
    query.bindValue(":shape", shape);
    query.bindValue(":permit", permit);
    query.bindValue(":date", date);

    success = query.exec();
    if (!success) {
        Logger::instance().error(QString("Failed to insert FOUR HANDS log entry: Job %1 - %2").arg(jobNumber, query.lastError().text()));
        return false;
    }

    return true;
}

bool FHDBManager::deleteLogEntry(int id)
{
    if (!m_dbManager->isInitialized()) {
        Logger::instance().error("Database not initialized for FOUR HANDS deleteLogEntry");
        return false;
    }

    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare("DELETE FROM fh_log WHERE id = :id");
    query.bindValue(":id", id);

    bool success = m_dbManager->executeQuery(query);
    if (success) {
        Logger::instance().info(QString("FOUR HANDS log entry deleted: ID %1").arg(id));
        if (m_trackerModel) {
            m_trackerModel->select(); // Refresh the model
        }
    } else {
        Logger::instance().error(QString("Failed to delete FOUR HANDS log entry: ID %1 - %2").arg(id).arg(query.lastError().text()));
    }

    return success;
}

bool FHDBManager::updateLogEntry(int id, const QString& jobNumber, const QString& description,
                                 const QString& postage, const QString& count,
                                 const QString& perPiece, const QString& mailClass,
                                 const QString& shape, const QString& permit,
                                 const QString& date)
{
    if (!m_dbManager->isInitialized()) {
        Logger::instance().error("Database not initialized for FOUR HANDS updateLogEntry");
        return false;
    }

    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare("UPDATE fh_log SET "
                  "job_number = :job_number, description = :description, postage = :postage, "
                  "count = :count, per_piece = :per_piece, class = :class, "
                  "shape = :shape, permit = :permit, date = :date "
                  "WHERE id = :id");

    query.bindValue(":id", id);
    query.bindValue(":job_number", jobNumber);
    query.bindValue(":description", description);
    query.bindValue(":postage", postage);
    query.bindValue(":count", count);
    query.bindValue(":per_piece", perPiece);
    query.bindValue(":class", mailClass);
    query.bindValue(":shape", shape);
    query.bindValue(":permit", permit);
    query.bindValue(":date", date);

    bool success = m_dbManager->executeQuery(query);
    if (success) {
        Logger::instance().info(QString("FOUR HANDS log entry updated: ID %1").arg(id));
        if (m_trackerModel) {
            m_trackerModel->select(); // Refresh the model
        }
    } else {
        Logger::instance().error(QString("Failed to update FOUR HANDS log entry: ID %1 - %2").arg(id).arg(query.lastError().text()));
    }

    return success;
}

bool FHDBManager::updateLogEntryForJob(const QString& jobNumber, const QString& description,
                                       const QString& postage, const QString& count,
                                       const QString& avgRate, const QString& mailClass,
                                       const QString& shape, const QString& permit,
                                       const QString& date)
{
    if (!m_dbManager->isInitialized()) {
        Logger::instance().error("Database not initialized for FOUR HANDS updateLogEntryForJob");
        return false;
    }

    // Update the existing log entry for this specific job
    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare("UPDATE fh_log SET "
                  "description = :description, postage = :postage, count = :count, "
                  "per_piece = :per_piece, class = :class, shape = :shape, "
                  "permit = :permit, date = :date "
                  "WHERE job_number = :job_number");

    query.bindValue(":job_number", jobNumber);
    query.bindValue(":description", description);
    query.bindValue(":postage", postage);
    query.bindValue(":count", count);
    query.bindValue(":per_piece", avgRate);
    query.bindValue(":class", mailClass);
    query.bindValue(":shape", shape);
    query.bindValue(":permit", permit);
    query.bindValue(":date", date);

    bool success = m_dbManager->executeQuery(query);
    if (success && query.numRowsAffected() > 0) {
        Logger::instance().info(QString("FOUR HANDS log entry updated for job %1: %2 pieces at %3")
                                   .arg(jobNumber, count, postage));
        if (m_trackerModel) {
            m_trackerModel->select(); // Refresh the model
        }
        return true;
    }
    
    // No rows were affected (no existing entry found for this job)
    Logger::instance().info(QString("No existing FOUR HANDS log entry found for job %1, will need to insert new")
                               .arg(jobNumber));
    return false;
}

bool FHDBManager::updateLogJobNumber(const QString& oldJobNumber, const QString& newJobNumber)
{
    if (!m_dbManager->isInitialized()) {
        Logger::instance().error("Database not initialized for FOUR HANDS updateLogJobNumber");
        return false;
    }

    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare("UPDATE fh_log SET job_number = :new_job_number WHERE job_number = :old_job_number");
    query.bindValue(":new_job_number", newJobNumber);
    query.bindValue(":old_job_number", oldJobNumber);

    const bool success = query.exec();
    if (success) {
        Logger::instance().info(QString("Updated FOUR HANDS log job number: %1 -> %2").arg(oldJobNumber, newJobNumber));
    } else {
        Logger::instance().error(QString("Failed FOUR HANDS job-number update: %1").arg(query.lastError().text()));
    }
    return success;
}

bool FHDBManager::saveJobState(const QString& jobNumber, const QString& dropNumber, const QString& year, const QString& month,
                               const QString& version,
                               int htmlDisplayState, bool jobDataLocked, bool postageDataLocked,
                               const QString& postage, const QString& count, const QString& lastExecutedScript)
{
    if (!m_dbManager->isInitialized()) {
        qDebug() << "Database not initialized";
        Logger::instance().error("Database not initialized for FOUR HANDS saveJobState");
        return false;
    }

    const QString normalizedJobNumber = jobNumber.trimmed();
    const QString normalizedDropNumber = dropNumber.trimmed().isEmpty() ? "1" : dropNumber.trimmed();
    const QString normalizedVersion = normalizeVersion(version);

    // Prevent phantom rows (no job_number = '').
    if (normalizedJobNumber.isEmpty()) {
        Logger::instance().warning("FOUR HANDS saveJobState: refusing to save state for empty job number");
        return false;
    }
    if (!isSupportedVersion(normalizedVersion)) {
        Logger::instance().warning(QString("FOUR HANDS saveJobState: refusing invalid version '%1'").arg(version));
        return false;
    }

    // Keep the existing normalization for Hospitality; Brand preserves historical keys.
    QSqlQuery normalizeQuery(m_dbManager->getDatabase());
    normalizeQuery.prepare(QStringLiteral(
                               "UPDATE fh_jobs SET version = :version "
                               "WHERE job_number = :job_number AND drop_number = :drop_number "
                               "AND year = :year AND month = :month "
                               "AND %1 = :version AND :version = 'HOSPITALITY' "
                               "AND COALESCE(version,'') != :version")
                               .arg(fhVersionSqlExpr()));
    normalizeQuery.bindValue(":version", normalizedVersion);
    normalizeQuery.bindValue(":job_number", normalizedJobNumber);
    normalizeQuery.bindValue(":drop_number", normalizedDropNumber);
    normalizeQuery.bindValue(":year", year);
    normalizeQuery.bindValue(":month", month);
    if (!m_dbManager->executeQuery(normalizeQuery)) {
        Logger::instance().error(QString("Failed to normalize legacy FOUR HANDS version before state save: %1")
                                     .arg(normalizeQuery.lastError().text()));
        return false;
    }

    const QString currentTime = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");

    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare(QStringLiteral("INSERT INTO fh_jobs ("
                  "job_number, drop_number, year, month, "
                  "html_display_state, job_data_locked, postage_data_locked, "
                  "postage, count, last_executed_script, version, created_at, updated_at"
                  ") VALUES ("
                  ":job_number, :drop_number, :year, :month, "
                  ":html_display_state, :job_data_locked, :postage_data_locked, "
                  ":postage, :count, :last_executed_script, %1, :created_at, :updated_at"
                  ") "
                  "ON CONFLICT(job_number, drop_number, year, month, version) DO UPDATE SET "
                  "html_display_state = excluded.html_display_state, "
                  "job_data_locked = excluded.job_data_locked, "
                  "postage_data_locked = excluded.postage_data_locked, "
                  "postage = excluded.postage, "
                  "count = excluded.count, "
                  "last_executed_script = excluded.last_executed_script, "
                  "updated_at = excluded.updated_at").arg(fhStoredVersionSql()));

    query.bindValue(":job_number", normalizedJobNumber);
    query.bindValue(":drop_number", normalizedDropNumber);
    query.bindValue(":year", year);
    query.bindValue(":month", month);
    query.bindValue(":html_display_state", htmlDisplayState);
    query.bindValue(":job_data_locked", jobDataLocked ? 1 : 0);
    query.bindValue(":postage_data_locked", postageDataLocked ? 1 : 0);
    query.bindValue(":postage", postage);
    query.bindValue(":count", count);
    query.bindValue(":last_executed_script", lastExecutedScript);
    query.bindValue(":version", normalizedVersion);
    query.bindValue(":created_at", currentTime);
    query.bindValue(":updated_at", currentTime);

    if (!m_dbManager->executeQuery(query)) {
        Logger::instance().error(QString("Failed to UPSERT FOUR HANDS job state for %1 drop %2 version %3 %4/%5: %6")
                                     .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month, query.lastError().text()));
        return false;
    }

    Logger::instance().info(QString("FOUR HANDS job state saved for %1 drop %2 version %3 %4/%5: postage=%6, count=%7, locked=%8")
                                .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month, postage, count, postageDataLocked ? "true" : "false"));
    return true;
}

bool FHDBManager::loadJobState(const QString& jobNumber, const QString& dropNumber, const QString& year, const QString& month,
                               const QString& version,
                               int& htmlDisplayState, bool& jobDataLocked, bool& postageDataLocked,
                               QString& postage, QString& count, QString& lastExecutedScript,
                               QString& versionOut)
{
    if (!m_dbManager->isInitialized()) {
        qDebug() << "Database not initialized";
        Logger::instance().error("Database not initialized for FOUR HANDS loadJobState");
        return false;
    }

    const QString normalizedJobNumber = jobNumber.trimmed();
    const QString normalizedDropNumber = dropNumber.trimmed().isEmpty() ? "1" : dropNumber.trimmed();
    const QString normalizedVersion = normalizeVersion(version);

    if (normalizedJobNumber.isEmpty()) {
        Logger::instance().warning("FOUR HANDS loadJobState: empty job number");
        return false;
    }
    if (!isSupportedVersion(normalizedVersion)) {
        Logger::instance().warning(QString("FOUR HANDS loadJobState: invalid version '%1' requested").arg(version));
        return false;
    }

    QSqlQuery query(m_dbManager->getDatabase());
    query.prepare(QStringLiteral(
                      "SELECT html_display_state, job_data_locked, postage_data_locked, "
                      "postage, count, last_executed_script, version "
                      "FROM fh_jobs "
                      "WHERE job_number = :job_number AND drop_number = :drop_number "
                      "AND year = :year AND month = :month "
                      "AND %1 = :version "
                      "ORDER BY (version = :version) DESC, updated_at DESC, id DESC LIMIT 1")
                      .arg(fhVersionSqlExpr()));
    query.bindValue(":job_number", normalizedJobNumber);
    query.bindValue(":drop_number", normalizedDropNumber);
    query.bindValue(":year", year);
    query.bindValue(":month", month);
    query.bindValue(":version", normalizedVersion);

    if (!m_dbManager->executeQuery(query)) {
        Logger::instance().error(QString("Failed to execute FOUR HANDS loadJobState query for %1 drop %2 version %3 %4/%5: %6")
                                     .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month, query.lastError().text()));
        return false;
    }

    if (!query.next()) {
        htmlDisplayState = 0;
        jobDataLocked = false;
        postageDataLocked = false;
        postage.clear();
        count.clear();
        lastExecutedScript.clear();
        versionOut.clear();
        Logger::instance().info(QString("No FOUR HANDS job state found for %1 drop %2 version %3 %4/%5, using defaults")
                                    .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month));
        return false;
    }

    htmlDisplayState = query.value("html_display_state").toInt();
    jobDataLocked = query.value("job_data_locked").toInt() == 1;
    postageDataLocked = query.value("postage_data_locked").toInt() == 1;
    postage = query.value("postage").toString();
    count = query.value("count").toString();
    lastExecutedScript = query.value("last_executed_script").toString();
    versionOut = normalizeVersion(query.value("version").toString());

    Logger::instance().info(QString("FOUR HANDS job state loaded for %1 drop %2 version %3 %4/%5: postage=%6, count=%7, locked=%8")
                                .arg(normalizedJobNumber, normalizedDropNumber, normalizedVersion, year, month, postage, count, postageDataLocked ? "true" : "false"));
    return true;
}
