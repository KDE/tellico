/***************************************************************************
    Copyright (C) 2019-2020 Robby Stephenson <robby@periapsis.org>
 ***************************************************************************/

/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU General Public License as        *
 *   published by the Free Software Foundation; either version 2 of        *
 *   the License or (at your option) version 3 or any later version        *
 *   accepted by the membership of KDE e.V. (or its successor approved     *
 *   by the membership of KDE e.V.), which shall act as a proxy            *
 *   defined in Section 14 of version 3 of the license.                    *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>. *
 *                                                                         *
 ***************************************************************************/

#include "colnectfetcher.h"
#include "ratelimiter.h"
#include "../collections/coincollection.h"
#include "../collections/stampcollection.h"
#include "../collections/comicbookcollection.h"
#include "../collections/cardcollection.h"
#include "../collections/gamecollection.h"
#include "../images/imagefactory.h"
#include "../gui/combobox.h"
#include "../gui/lineedit.h"
#include "../utils/guiproxy.h"
#include "../utils/tellico_utils.h"
#include "../entry.h"
#include "../fieldformat.h"
#include "../tellico_debug.h"

#include <KLocalizedString>
#include <KConfigGroup>
#include <KJobUiDelegate>
#include <KJobWidgets>
#include <KIO/StoredTransferJob>
#include <KCountryFlagEmojiIconEngine>
#include <KLanguageName>

#include <QLabel>
#include <QFile>
#include <QTextStream>
#include <QGridLayout>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonValue>
#include <QJsonObject>
#include <QRegularExpression>
#include <QApplicationStatic>

#include <algorithm>

using namespace Qt::Literals::StringLiterals;

using Tellico::Fetch::RateLimiter;

namespace {
  static const char* COLNECT_API_URL = "https://api.tellico-project.org/colnect";
//  static const char* COLNECT_API_URL = "https://api.colnect.net";
  static const char* COLNECT_IMAGE_URL = "https://i.colnect.net";
  static const char* COLNECT_LINK_URL = "https://colnect.com";

  QList<RateLimiter::Tier> colnectTiers() {
    using namespace std::chrono_literals;
    return {{u"daily"_s, 1000, 24h,
        {u"x-ratelimit-limit"_s,
         u"x-ratelimit-remaining"_s,
         u"x-ratelimit-reset"_s,
         RateLimiter::ResetFormat::UnixSeconds}}};
  }

  Q_APPLICATION_STATIC(RateLimiter,
                       s_colnectRateLimiter,
                       colnectTiers())

  RateLimiter& colnectLimiter() {
    return *s_colnectRateLimiter;
  }
}

using Tellico::Fetch::ColnectFetcher;

ColnectFetcher::ColnectFetcher(QObject* parent_)
    : Fetcher(parent_)
    , m_started(false)
    , m_locale(QStringLiteral("en"))
    , m_imageSize(LargeImage)
    , m_lastCollType(-1) {
}

ColnectFetcher::~ColnectFetcher() = default;

QString ColnectFetcher::source() const {
  return m_name.isEmpty() ? defaultName() : m_name;
}

QString ColnectFetcher::attribution() const {
  return QStringLiteral("Catalog information courtesy of Colnect, an online collectors community.");
}

bool ColnectFetcher::canSearch(Fetch::FetchKey k) const {
  return k == Title || k == Keyword;
}

bool ColnectFetcher::canFetch(int type) const {
  return type == Data::Collection::Coin
      || type == Data::Collection::Stamp
      || type == Data::Collection::Card
      || type == Data::Collection::ComicBook
      || type == Data::Collection::Game;
}

void ColnectFetcher::readConfigHook(const KConfigGroup& config_) {
  QString k = config_.readEntry("Locale", "en");
  if(!k.isEmpty()) {
    m_locale = k.toLower();
  }
  Q_ASSERT_X(m_locale.length() == 2, "ColnectFetcher::readConfigHook", "lang should be 2 char short iso");
  const int imageSize = config_.readEntry("Image Size", -1);
  if(imageSize > -1) {
    m_imageSize = static_cast<ImageSize>(imageSize);
  }
  m_countryCode = config_.readEntry("Country"); // ok to be empty
}

void ColnectFetcher::search() {
  m_started = true;
  m_year.clear();

  QUrl u(QString::fromLatin1(COLNECT_API_URL));
  // Colnect API calls are encoded as a path
  QString query(QLatin1Char('/') + m_locale);

  QString value = request().value();
  if(request().key() != Raw) {
    // pull out year, keep the regexp a little loose, but make sure year is valid
    // also avoid matching on isbn values by using word boundary
    static const QRegularExpression yearRX(QStringLiteral("\\b[12][8901][0-9]{2}\\b"));
    auto match = yearRX.match(value);
    if(match.hasMatch()) {
      m_year = match.captured(0);
      value = value.remove(yearRX);
      myLog() << "Capturing year value from search string:" << m_year;
    }
  }
  // now the search value can't continue a slash so swap for a space
  value.replace(QLatin1Char('/'), QLatin1Char(' '));

  switch(collectionType()) {
    case Data::Collection::Coin:
      m_category = QStringLiteral("coins");
      break;
    case Data::Collection::Stamp:
      m_category = QStringLiteral("stamps");
      break;
    case Data::Collection::ComicBook:
      m_category = QStringLiteral("comics");
      break;
    case Data::Collection::Card:
      m_category = QStringLiteral("sports_cards");
      break;
    case Data::Collection::Game:
      m_category = QStringLiteral("video_games");
      break;
    default:
      myWarning() << "Colnect category type not available for" << collectionType();
      stop();
      return;
  }

  switch(request().key()) {
    case Title:
      {
        query += QStringLiteral("/list/cat/") + m_category;
        if(!m_year.isEmpty()) {
          if(collectionType() == Data::Collection::Coin) {
            query += QStringLiteral("/mint_year/");
          } else if(collectionType() == Data::Collection::Card) {
            query += QStringLiteral("/season/");
          } else {
            query += QStringLiteral("/year/");
          }
          query += m_year;
        }
      }
      if(!m_countryCode.isEmpty()) {
        query += QStringLiteral("/country/") + m_countryCode;
      }
      // everything left is for the item description
      query += QStringLiteral("/item_name/") + value.simplified();
      break;

    case Keyword:
      {
        query += QStringLiteral("/list/cat/") + m_category;
        if(!m_year.isEmpty()) {
          if(collectionType() == Data::Collection::Coin) {
            query += QStringLiteral("/mint_year/");
          } else {
            query += QStringLiteral("/year/");
          }
          query += m_year;
        }
      }
      if(!m_countryCode.isEmpty()) {
        query += QStringLiteral("/country/") + m_countryCode;
      }
      // everything left is for the item description
      query += QStringLiteral("/description/") + value.simplified();
      break;

    case Raw:
      query += QStringLiteral("/item/cat/") + m_category + QStringLiteral("/id/") + value;
      break;

    default:
      myWarning() << source() << "- key not recognized:" << request().key();
      stop();
      return;
  }

  u.setPath(u.path() + query);
//  myLog() << "Reading" << u.toDisplayString();

  m_job = KIO::storedGet(u, KIO::NoReload, KIO::HideProgressInfo);
  Tellico::addUserAgent(m_job);
  KJobWidgets::setWindow(m_job, GUI::Proxy::widget());
  connect(m_job.data(), &KJob::result, this, &ColnectFetcher::slotComplete);
  if(!colnectLimiter().addJob(m_job)) {
    stop();
  }
}

void ColnectFetcher::stop() {
  if(!m_started) {
    return;
  }
  if(m_job) {
    m_job->kill();
    m_job = nullptr;
  }
  m_started = false;
  Q_EMIT signalDone(this);
}

Tellico::Data::EntryPtr ColnectFetcher::fetchEntryHook(uint uid_) {
  Data::EntryPtr entry = m_entries.value(uid_);
  if(!entry) {
    myWarning() << "no entry in dict";
    return Data::EntryPtr();
  }

  // if there's a colnect-id in the entry, need to fetch all the data
  const QString id = entry->field(QStringLiteral("colnect-id"));
  if(!id.isEmpty()) {
    QUrl u(QString::fromLatin1(COLNECT_API_URL));
    const QString query(QLatin1Char('/') + m_locale +
                        QStringLiteral("/item/cat/") + m_category +
                        QStringLiteral("/id/") + id);
    u.setPath(u.path() + query);
//    myLog() << "Reading" << u.toDisplayString();

    QPointer<KIO::StoredTransferJob> job = KIO::storedGet(u, KIO::NoReload, KIO::HideProgressInfo);
    KJobWidgets::setWindow(job, GUI::Proxy::widget());
    if(!colnectLimiter().execJob(job)) {
      myDebug() << "Colnect item data:" << job->errorString() << u;
      return entry;
    }
    const QByteArray data = job->data();
    if(data.isEmpty()) {
      myDebug() << "no colnect item data for" << u;
      return entry;
    }
#if 0
    myWarning() << "Remove item debug from colnectfetcher.cpp [colnectitemtest.json]";
    QFile file(QStringLiteral("/tmp/colnectitemtest.json"));
    if(file.open(QIODevice::WriteOnly)) {
      QTextStream t(&file);
      t << data;
    }
    file.close();
#endif
    QJsonParseError jsonError;
    QJsonDocument doc = QJsonDocument::fromJson(data, &jsonError);
    Q_ASSERT_X(!doc.isNull(), "colnect", jsonError.errorString().toUtf8().constData());
    const QVariantList resultList = doc.array().toVariantList();
    Q_ASSERT_X(!resultList.isEmpty(), "colnect", "no item results");
    Q_ASSERT_X(resultList.at(0).canConvert<QString>(), "colnect",
               "Weird single item result, first value is not a string");
    populateEntry(entry, resultList);
  }

  // image might still be a URL only
  loadImage(entry, QStringLiteral("obverse"));
  loadImage(entry, QStringLiteral("reverse"));
  loadImage(entry, QStringLiteral("image")); // stamp image
  loadImage(entry, QStringLiteral("cover"));
  loadImage(entry, QStringLiteral("front"));
  loadImage(entry, QStringLiteral("back"));

  // don't want to include id
  entry->setField(QStringLiteral("colnect-id"), QString());
  return entry;
}

Tellico::Fetch::FetchRequest ColnectFetcher::updateRequest(Data::EntryPtr entry_) {
  const QString title = entry_->field(QStringLiteral("title"));
  if(!title.isEmpty()) {
    return FetchRequest(Keyword, title);
  }
  return FetchRequest();
}

void ColnectFetcher::slotComplete(KJob* job_) {
  KIO::StoredTransferJob* job = static_cast<KIO::StoredTransferJob*>(job_);

  const QByteArray data = job->data();
  if(job->error() && data.isEmpty()) {
    const auto msg = colnectLimiter().rateMessage();
    if(msg.isEmpty()) {
      job->uiDelegate()->showErrorMessage();
    } else {
      message(msg, MessageHandler::Warning);
    }
    stop();
    return;
  }

  // see bug 319662. If fetcher is canceled, job is killed
  // if the pointer is retained, it gets double-deleted
  m_job = nullptr;

#if 0
  myWarning() << "Remove debug from colnectfetcher.cpp [colnecttest.json]";
  QFile f(QStringLiteral("/tmp/colnecttest.json"));
  if(f.open(QIODevice::WriteOnly)) {
    QTextStream t(&f);
    t << data;
  }
  f.close();
#endif

  QJsonParseError jsonError;
  QJsonDocument doc = QJsonDocument::fromJson(data, &jsonError);
  if(doc.isNull()) {
    myDebug() << "null JSON document:" << jsonError.errorString();
    message(jsonError.errorString(), MessageHandler::Error);
    stop();
    return;
  }
  const QVariantList resultList = doc.array().toVariantList();
  if(resultList.isEmpty()) {
    if(const auto obj = doc.object(); obj.contains("error"_L1)) {
      myLog() << obj["error"_L1].toString();
      message(obj["error"_L1].toString(), MessageHandler::Error);
    } else {
      myLog() << "No results";
    }
    stop();
    return;
  }

  m_hasMoreResults = false; // for now, no continued searches

  Data::CollPtr coll;
  switch(collectionType()) {
    case Data::Collection::Coin:
      coll = new Data::CoinCollection(true);
      break;
    case Data::Collection::Stamp:
      coll = new Data::StampCollection(true);
      break;
    case Data::Collection::ComicBook:
      coll = new Data::ComicBookCollection(true);
      break;
    case Data::Collection::Card:
      coll = new Data::CardCollection(true);
      break;
    case Data::Collection::Game:
      coll = new Data::GameCollection(true);
      break;
    default:
      myWarning() << "no collection pointer for type" << collectionType();
      break;
  }
  Q_ASSERT(coll);
  if(!coll) {
    stop();
    return;
  }
  // placeholder for colnect id, to be removed later
  Data::FieldPtr f1(new Data::Field(QStringLiteral("colnect-id"), QString()));
  coll->addField(f1);

  const QString series(QStringLiteral("series"));
  if(!coll->hasField(series) && optionalFields().contains(series)) {
    Data::FieldPtr field(new Data::Field(series, i18n("Series")));
    field->setCategory(i18n("General"));
    field->setFlags(Data::Field::AllowCompletion | Data::Field::AllowGrouped);
    coll->addField(field);
  }

  const QString desc(QStringLiteral("description"));
  if(!coll->hasField(desc) && optionalFields().contains(desc)) {
    Data::FieldPtr field(new Data::Field(desc, i18n("Description"), Data::Field::Para));
    coll->addField(field);
  }

  // if the first item in the array is a string, probably a single item result, possibly from a Raw query
  if(resultList.at(0).canConvert<QString>()) {
    Data::EntryPtr entry(new Data::Entry(coll));
    populateEntry(entry, resultList);

    FetchResult* r = new FetchResult(this, entry);
    m_entries.insert(r->uid, entry);
    Q_EMIT signalResultFound(r);

    stop();
    return;
  }

  // here, we have multiple results to loop through
  for(const QVariant& result : resultList) {
    // be sure to check that the fetcher has not been stopped
    // crashes can occur if not
    if(!m_started) {
      break;
    }

    Data::EntryPtr entry(new Data::Entry(coll));
    //list action - returns array of [item_id,series_id,producer_id,front_picture_id, back_picture_id,item_description,catalog_codes,item_name]
    // comics, title is field #7
    const QVariantList values = result.toJsonArray().toVariantList();
    entry->setField(QStringLiteral("colnect-id"), values.first().toString());
    if(optionalFields().contains(desc)) {
      entry->setField(desc, values.last().toString());
    }
    // fake a description with the series field for derived titles
    auto titleField = coll->fieldByName(coll->titleField());
    if(titleField && titleField->hasFlag(Data::Field::Derived)) {
      entry->setField(QStringLiteral("series"), values.at(7).toString());
    } else {
      entry->setField(QStringLiteral("title"), values.at(7).toString());
    }
    if(collectionType() == Data::Collection::ComicBook) {
      entry->setField(QStringLiteral("pub_year"), m_year);
    } else {
      entry->setField(QStringLiteral("year"), m_year);
    }

    FetchResult* r = new FetchResult(this, entry);
    m_entries.insert(r->uid, entry);
    Q_EMIT signalResultFound(r);
  }

  stop();
}

#define READ_AND_SET(NAME, FIELD) \
  { \
    const int idx = m_colnectFields.value(QStringLiteral(NAME), -1); \
    if(idx > -1) { \
      entry_->setField(QStringLiteral(FIELD), resultList_.at(idx).toString()); \
    } \
  }
#define READ_AND_SET_OPTIONAL(NAME, FIELD) \
  { \
    const QString fieldName = QStringLiteral(FIELD); \
    const int idx = m_colnectFields.value(QStringLiteral(NAME), -1); \
    if(idx > -1 && optionalFields().contains(fieldName)) { \
      entry_->setField(fieldName, resultList_.at(idx).toString()); \
    } \
  }
#define READ_AND_SET_IMAGE(NAME, FIELD) \
  { \
    const int idx = m_colnectFields.value(QStringLiteral(NAME), -1); \
    if(idx > -1) { \
      entry_->setField(QStringLiteral(FIELD), \
                       imageUrl(resultList_.at(0).toString(), resultList_.at(idx).toString())); \
    } \
  }
#define READ_AND_SET_OPTIONAL_IMAGE(NAME, FIELD) \
  { \
    const QString fieldName = QStringLiteral(FIELD); \
    const int idx = m_colnectFields.value(QStringLiteral(NAME), -1); \
    if(idx > -1 && optionalFields().contains(fieldName)) { \
      entry_->setField(fieldName, \
                       imageUrl(resultList_.at(0).toString(), resultList_.at(idx).toString())); \
    } \
  }

void ColnectFetcher::populateEntry(Data::EntryPtr entry_, const QVariantList& resultList_) {
  if(m_colnectFields.isEmpty() || m_lastCollType != collectionType()) {
    m_lastCollType = collectionType();
    readDataList();
    // set minimum size of list here (cards are 23)
    if(m_colnectFields.count() < 23) {
      myDebug() << "below minimum field count," << m_colnectFields.count();
      return;
    }
  }
  if(resultList_.count() != m_colnectFields.count()) {
    myDebug() << "field count mismatch! Got" << resultList_.count() << ", expected" << m_colnectFields.count();
    return;
  }

#if 0
  auto i = m_colnectFields.constBegin();
  while(i != m_colnectFields.constEnd()) {
    if(!resultList_.at(i.value()).toString().isEmpty())
      myDebug() << i.key() << ": " << resultList_.at(i.value()).toString();
    ++i;
  }
#endif

  READ_AND_SET_OPTIONAL("Series", "series");

  int idx = m_colnectFields.value(QStringLiteral("Description"), -1);
  static const QString desc(QStringLiteral("description"));
  if(idx > -1 && optionalFields().contains(desc)) {
    static const QString name(QStringLiteral("Name"));
    auto idxName = m_colnectFields.value(name, -1);
    QString s = resultList_.at(idx).toString().trimmed();
    s.replace(QLatin1String("[b]"), QLatin1String("<b>"));
    s.replace(QLatin1String("[/b]"), QLatin1String("</b>"));
    // use the name as the description for stamps since the title includes it
    // put the description text into the comments
    if(collectionType() == Data::Collection::Stamp) {
      if(idxName > -1) {
        entry_->setField(desc, resultList_.at(idxName).toString());
      }
      entry_->setField(QStringLiteral("comments"), s);
    } else {
      // if description is empty, just use the name
      if(s.isEmpty() && idxName > -1) {
        entry_->setField(desc, resultList_.at(idxName).toString());
      } else {
        entry_->setField(desc, s);
      }
    }
  }
  switch(collectionType()) {
    case Data::Collection::Coin:
      populateCoinEntry(entry_, resultList_);
      break;
    case Data::Collection::Stamp:
      populateStampEntry(entry_, resultList_);
      break;
    case Data::Collection::ComicBook:
      populateComicEntry(entry_, resultList_);
      break;
    case Data::Collection::Card:
      populateCardEntry(entry_, resultList_);
      break;
    case Data::Collection::Game:
      populateGameEntry(entry_, resultList_);
      break;
  }

  static const QString colnect(QStringLiteral("colnect"));
  if(optionalFields().contains(colnect)) {
    if(!entry_->collection()->hasField(colnect)) {
      Data::FieldPtr field(new Data::Field(colnect, i18n("Colnect Link"), Data::Field::URL));
      field->setCategory(i18n("General"));
      entry_->collection()->addField(field);
    }
    QUrl link(QString::fromLatin1(COLNECT_LINK_URL));
    const QString path(QLatin1Char('/') + m_locale +
                       QLatin1Char('/') + m_category +
                       QLatin1Char('/') + m_category.chopped(1) +
                       QLatin1Char('/') + entry_->field(QStringLiteral("colnect-id")) +
                       QLatin1Char('-') + URLize(resultList_.at(0).toString()));
    link.setPath(link.path() + path);
    entry_->setField(colnect, link.url());
  }
}

void ColnectFetcher::populateCoinEntry(Data::EntryPtr entry_, const QVariantList& resultList_) {
  auto coll = entry_->collection();
  const QString mintage(QStringLiteral("mintage"));
  if(!coll->hasField(mintage) && optionalFields().contains(mintage)) {
    Data::FieldPtr field(new Data::Field(mintage, i18n("Mintage"), Data::Field::Number));
    field->setCategory(i18n("General"));
    coll->addField(field);
  }

  int idx = m_colnectFields.value(QStringLiteral("Issued on"), -1);
  // the year may have already been set in the query term
  if(m_year.isEmpty() && idx > -1) {
    entry_->setField(QStringLiteral("year"), resultList_.at(idx).toString().left(4));
  }

  idx = m_colnectFields.value(QStringLiteral("Currency"), -1);
  if(idx > -1) {
    entry_->setField(QStringLiteral("currency"), resultList_.at(idx).toString());
    idx = m_colnectFields.value(QStringLiteral("FaceValue"), -1);
    if(idx > -1) {
      // bad assumption, but go with it. First char is currency symbol
      QString currency = entry_->field(QStringLiteral("currency"));
      if(!currency.isEmpty()) currency.truncate(1);
      const double value = resultList_.at(idx).toDouble();
      if(value > 0) {
        // don't assume the value is in system currency
        entry_->setField(QStringLiteral("denomination"),
                         QLocale::system().toCurrencyString(value, currency));
      }
    }
  }

  READ_AND_SET("Country", "country");
  READ_AND_SET_OPTIONAL("Known mintage", "mintage");
  READ_AND_SET_OPTIONAL_IMAGE("FrontPicture", "obverse");
  READ_AND_SET_OPTIONAL_IMAGE("BackPicture", "reverse");
}

void ColnectFetcher::populateStampEntry(Data::EntryPtr entry_, const QVariantList& resultList_) {
  auto coll = entry_->collection();
  const QString stanleygibbons(QStringLiteral("stanley-gibbons"));
  if(!coll->hasField(stanleygibbons) && optionalFields().contains(stanleygibbons)) {
    Data::FieldPtr field(new Data::Field(stanleygibbons, i18nc("Stanley Gibbons stamp catalog code", "Stanley Gibbons")));
    field->setCategory(i18n("General"));
    coll->addField(field);
  }

  const QString michel(QStringLiteral("michel"));
  if(!coll->hasField(michel) && optionalFields().contains(michel)) {
    Data::FieldPtr field(new Data::Field(michel, i18nc("Michel stamp catalog code", "Michel")));
    field->setCategory(i18n("General"));
    coll->addField(field);
  }

  int idx = m_colnectFields.value(QStringLiteral("Issued on"), -1);
  // the year may have already been set in the query term
  if(m_year.isEmpty() && idx > -1) {
    entry_->setField(QStringLiteral("year"), resultList_.at(idx).toString().left(4));
  }

  idx = m_colnectFields.value(QStringLiteral("Currency"), -1);
  if(idx > -1) {
    entry_->setField(QStringLiteral("currency"), resultList_.at(idx).toString());
    idx = m_colnectFields.value(QStringLiteral("FaceValue"), -1);
    if(idx > -1) {
      // bad assumption, but go with it. First char is currency symbol
      QString currency = entry_->field(QStringLiteral("currency"));
      if(!currency.isEmpty()) currency.truncate(1);
      const double value = resultList_.at(idx).toDouble();
      // don't assume the value is in system currency
      entry_->setField(QStringLiteral("denomination"),
                       QLocale::system().toCurrencyString(value, currency));
    }
  }

  READ_AND_SET("Gum", "gummed");
  READ_AND_SET("Country", "country");

  idx = m_colnectFields.value(QStringLiteral("Colors"), -1);
  if(idx > -1) {
    const int colorId = resultList_.at(idx).toInt();
    if(colorId > 0) {
      if(!m_itemNames.contains("colors")) {
        readItemNames("colors");
      }
      entry_->setField(QStringLiteral("color"), m_itemNames.value("colors").value(colorId));
    }
  }

  // catalog codes
  idx = m_colnectFields.value(QStringLiteral("Catalog Codes"), -1);
  if(idx > -1) {
    // split by comma, look for prefix
    QStringList codes = resultList_.at(idx).toString().split(QLatin1Char(','));
    Q_FOREACH(const QString& code, codes) {
      const QString prefix = code.section(QLatin1Char(':'), 0, 0).trimmed();
      const QString value = code.section(QLatin1Char(':'), 1, 1).trimmed();
      // 'SG' for Stanley Gibbons, 'Sc' for Scott, 'Mi' for Michel and 'Yv' for Yvert & Tellier.
      if(prefix == "Sc"_L1) {
        entry_->setField(QStringLiteral("scott"), value);
      } else if(prefix == "Sg"_L1 && optionalFields().contains(QStringLiteral("stanley-gibbons"))) {
        entry_->setField(QStringLiteral("stanley-gibbons"), value);
      } else if(prefix == "Mi"_L1 && optionalFields().contains(QStringLiteral("michel"))) {
        entry_->setField(QStringLiteral("michel"), value);
      }
    }
  }

  READ_AND_SET_IMAGE("FrontPicture", "image");
}

void ColnectFetcher::populateComicEntry(Data::EntryPtr entry_, const QVariantList& resultList_) {
  READ_AND_SET("Name", "title");

  int idx = m_colnectFields.value(QStringLiteral("Issued on"), -1);
  // the year may have already been set in the query term
  if(m_year.isEmpty() && idx > -1) {
    entry_->setField(QStringLiteral("pub_year"), resultList_.at(idx).toString().left(4));
  }

  static const QRegularExpression spaceCommaRx(QStringLiteral("\\s*,\\s*"));
  auto hasSpace = [](const QString& s) {
    return s.contains(QLatin1Char(' '));
  };

  idx = m_colnectFields.value(QStringLiteral("Writer"), -1);
  if(idx > -1) {
    QString writer = resultList_.at(idx).toString();
    // colnect is inconsistent with comma separators. Sometimes it's between first and last name,
    // sometimes between multiple people, so only split if there is also a white space in each value
    const auto list = writer.split(spaceCommaRx);
    if(list.count() > 1 && std::all_of(list.begin(), list.end(), hasSpace)) {
      writer = list.join(Tellico::FieldFormat::delimiterString());
    }
    entry_->setField(QStringLiteral("writer"), writer);
  }

  idx = m_colnectFields.value(QStringLiteral("CoverArtist"), -1);
  if(idx > -1) {
    QString artist = resultList_.at(idx).toString();
    const auto list = artist.split(spaceCommaRx);
    if(list.count() > 1 && std::all_of(list.begin(), list.end(), hasSpace)) {
      artist = list.join(Tellico::FieldFormat::delimiterString());
    }
    entry_->setField(QStringLiteral("artist"), artist);
  }

  READ_AND_SET("Publisher", "publisher");
  READ_AND_SET("IssuingNumber", "issue");
  READ_AND_SET("Edition", "edition");
  READ_AND_SET("Genre", "genre");
  READ_AND_SET_IMAGE("FrontPicture", "cover");
}

void ColnectFetcher::populateCardEntry(Data::EntryPtr entry_, const QVariantList& resultList_) {
  READ_AND_SET("Type", "series");
  READ_AND_SET("Brand", "brand");
  READ_AND_SET("Number", "number");
  READ_AND_SET("League", "type");

  QString playerFilter;
  int idx = m_colnectFields.value(QStringLiteral("Issued on"), -1);
  // the year may have already been set in the query term
  QString year = m_year;
  if(m_year.isEmpty() && idx > -1) {
    year = resultList_.at(idx).toString().left(4);
    entry_->setField(QStringLiteral("year"), year);
  }
  if(!year.isEmpty()) {
    playerFilter += QStringLiteral("/season/") + year;
  }
  // leverage league filter to reduce number of player results
  idx = m_colnectFields.value(QStringLiteral("League"), -1);
  if(idx > -1) {
    if(!m_itemNames.contains("leagues")) {
      readItemNames("leagues");
    }
    // now have to reverse lookup leagueId from name
    const auto leagueHash = m_itemNames.value("leagues");
    const auto leagueId = leagueHash.key(resultList_.at(idx).toString(), -1);
    if(leagueId > -1) {
      playerFilter += QStringLiteral("/league/") + QString::number(leagueId);
    }
  }

  idx = m_colnectFields.value(QStringLiteral("Players"), -1);
  if(idx > -1) {
    const int playerId = resultList_.at(idx).toInt();
    if(playerId > 0) {
      if(!m_itemNames.contains("players")) {
        readItemNames("players", playerFilter);
      }
      entry_->setField(QStringLiteral("player"), m_itemNames.value("players").value(playerId));
    }
  }

  idx = m_colnectFields.value(QStringLiteral("Teams"), -1);
  if(idx > -1) {
    const int teamId = resultList_.at(idx).toInt();
    if(teamId > 0) {
      if(!m_itemNames.contains("teams")) {
        readItemNames("teams");
      }
      entry_->setField(QStringLiteral("team"), m_itemNames.value("teams").value(teamId));
    }
  }

  READ_AND_SET_IMAGE("FrontPicture", "front");
  READ_AND_SET_IMAGE("BackPicture", "back");
}

void ColnectFetcher::populateGameEntry(Data::EntryPtr entry_, const QVariantList& resultList_) {
  auto coll = entry_->collection();
  const QString pegi(QStringLiteral("pegi"));
  if(!coll->hasField(pegi) && optionalFields().contains(pegi)) {
    coll->addField(Data::Field::createDefaultField(Data::Field::PegiField));
  }

  READ_AND_SET("Name", "title");
  READ_AND_SET("Publisher", "publisher");
  READ_AND_SET("Description", "description");
  READ_AND_SET("Genre", "genre");
  READ_AND_SET_IMAGE("FrontPicture", "cover");

  int idx = m_colnectFields.value(QStringLiteral("Console"), -1);
  if(idx > -1) {
    entry_->setField(QStringLiteral("platform"),
                     Data::GameCollection::normalizePlatform(resultList_.at(idx).toString()));
  }

  idx = m_colnectFields.value(QStringLiteral("Issued on"), -1);
  // the year may have already been set in the query term
  if(m_year.isEmpty() && idx > -1) {
    entry_->setField(QStringLiteral("year"), resultList_.at(idx).toString().left(4));
  }

  idx = m_colnectFields.value(QStringLiteral("Rating"), -1);
  if(idx > -1) {
    // can have both esrb and pegi rating
    const auto ratings = resultList_.at(idx).toString().split(QLatin1Char('/'));
    Q_FOREACH(auto rating, ratings) {
      rating = rating.simplified();
      if(rating.startsWith("ESRB"_L1)) {
        rating = rating.mid(5);
        Data::GameCollection::EsrbRating esrb = Data::GameCollection::UnknownEsrb;
        if(rating == "U"_L1)         esrb = Data::GameCollection::Unrated;
        else if(rating == "T"_L1)    esrb = Data::GameCollection::Teen;
        else if(rating == "E"_L1)    esrb = Data::GameCollection::Everyone;
        else if(rating == "E10+"_L1) esrb = Data::GameCollection::Everyone10;
        else if(rating == "EC"_L1)   esrb = Data::GameCollection::EarlyChildhood;
        else if(rating == "A"_L1)    esrb = Data::GameCollection::Adults;
        else if(rating == "M"_L1)    esrb = Data::GameCollection::Mature;
        else if(rating == "RP"_L1)   esrb = Data::GameCollection::Pending;
        if(esrb != Data::GameCollection::UnknownEsrb) {
          entry_->setField(QStringLiteral("certification"), Data::GameCollection::esrbRating(esrb));
        }
      } else if(rating.startsWith("PEGI"_L1) && optionalFields().contains(QStringLiteral("pegi"))) {
        static const QRegularExpression pegiRx(QStringLiteral("^PEGI \\d\\d?"));
        auto pegiMatch = pegiRx.match(rating);
        if(pegiMatch.hasMatch()) {
          entry_->setField(QStringLiteral("pegi"), pegiMatch.captured(0));
        }
      }
    }
  }
}

#undef READ_AND_SET
#undef READ_AND_SET_OPTIONAL
#undef READ_AND_SET_IMAGE
#undef READ_AND_SET_OPTIONAL_IMAGE

void ColnectFetcher::loadImage(Data::EntryPtr entry_, const QString& fieldName_) {
  const QString image = entry_->field(fieldName_);
  if(image.contains(QLatin1Char('/'))) {
    const QString id = ImageFactory::addImage(QUrl::fromUserInput(image), true /* quiet */);
    if(id.isEmpty()) {
      myLog() << "Failed to load" << image;
      message(i18n("The cover image could not be loaded."), MessageHandler::Warning);
    }
    // empty image ID is ok
    entry_->setField(fieldName_, id);
  }
}

Tellico::Fetch::ConfigWidget* ColnectFetcher::configWidget(QWidget* parent_) const {
  return new ColnectFetcher::ConfigWidget(parent_, this);
}

QString ColnectFetcher::defaultName() {
  return QStringLiteral("Colnect"); // no translation
}

QString ColnectFetcher::defaultIcon() {
  return favIcon("https://colnect.com");
}

Tellico::StringHash ColnectFetcher::allOptionalFields() {
  StringHash hash;
  hash[QStringLiteral("colnect")] = i18n("Colnect Link");
  // treat images as optional since Colnect doesn't break out different images for each year
  hash[QStringLiteral("obverse")] = i18n("Obverse");
  hash[QStringLiteral("reverse")] = i18n("Reverse");
  hash[QStringLiteral("series")] = i18n("Series");
  /* TRANSLATORS: Mintage refers to the number of coins minted */
  hash[QStringLiteral("mintage")] = i18n("Mintage");
  hash[QStringLiteral("description")] = i18n("Description");
  hash[QStringLiteral("stanley-gibbons")] = i18nc("Stanley Gibbons stamp catalog code", "Stanley Gibbons");
  hash[QStringLiteral("michel")] = i18nc("Michel stamp catalog code", "Michel");
  hash[QStringLiteral("pegi")] = i18n("PEGI Rating");
  return hash;
}

// Colnect specific method of turning name text into a slug
//  $str = html_entity_decode($str, ENT_QUOTES, 'UTF-8');
//  $str = preg_replace('/&[^;]+;/', '_', $str); # change HTML elements to underscore
//  $str = str_replace(array('.', '"', '>', '<', '\\', ':', '/', '?', '#', '[', ']', '@', '!', '$', '&', '\'', '(', ')', '*', '+', ',', ';', '='), '', $str);
//  $str = preg_replace('/[\s_]+/', '_', $str); # any space sequence becomes a single underscore
//  $str = trim($str, '_'); # trim underscores
QString ColnectFetcher::URLize(const QString& name_) {
  static const QString underscore(QStringLiteral("_"));
  static const QRegularExpression htmlElements(QStringLiteral("&[^;]+;"));
  static const QRegularExpression toRemove(QStringLiteral("[.\"><\\:/?#\\[\\]@!$&'()*+,;=]"));
  static const QRegularExpression spaces(QStringLiteral("\\s"));
  QString slug = name_;
  slug.replace(htmlElements, underscore);
  slug.remove(toRemove);
  slug.replace(spaces, underscore);
  while(slug.startsWith(underscore)) slug = slug.mid(1);
  while(slug.endsWith(underscore)) slug.chop(1);
  return slug;
}

QString ColnectFetcher::imageUrl(const QString& name_, const QString& id_) {
  if(m_imageSize == NoImage) return QString();
  const QString nameSlug = URLize(name_);
  const int id = id_.toInt();
  if(id == 0) return QString();
  QUrl u(QString::fromLatin1(COLNECT_IMAGE_URL));
  // uses 't' for thumbnail, use 'f' for full-size
  u.setPath(QStringLiteral("/%1/%2/%3/%4.jpg")
                           .arg(m_imageSize == SmallImage ? QLatin1Char('t') : QLatin1Char('f'))
                           .arg(id / 1000)
                           .arg(id % 1000, 3, 10, QLatin1Char('0'))
                           .arg(nameSlug));
//  myDebug() << "Image url:" << u;
  return u.toString();
}

void ColnectFetcher::readDataList() {
  QUrl u(QString::fromLatin1(COLNECT_API_URL));
  // Colnect API calls are encoded as a path
  const QString query(QLatin1Char('/') + m_locale +
                      QStringLiteral("/field_titles/cat/") + m_category +
                      QLatin1Char('/'));
  u.setPath(u.path() + query);
//  myLog() << "Reading Colnect fields from" << u.toDisplayString();

  auto job = KIO::storedGet(u, KIO::NoReload, KIO::HideProgressInfo);
  const auto data = colnectLimiter().execJob(job) ? job->data() : QByteArray();

  QJsonParseError jsonError;
  QJsonDocument doc = QJsonDocument::fromJson(data, &jsonError);
  if(doc.isNull()) {
    myDebug() << "null JSON document in colnect fields:" << jsonError.errorString();
    return;
  }
  QVariantList resultList = doc.array().toVariantList();
  if(resultList.isEmpty()) {
    myDebug() << "no colnect field results";
    return;
  }
  m_colnectFields.clear();
  for(int i = 0; i < resultList.size(); ++i) {
    m_colnectFields.insert(resultList.at(i).toString(), i);
  }
//  myDebug() << "Colnect fields:" << m_colnectFields;
}

void ColnectFetcher::readItemNames(const QByteArray& item_, const QString& filter_) {
  QUrl u(QString::fromLatin1(COLNECT_API_URL));
  // Colnect API calls are encoded as a path
  const QString query(QLatin1Char('/') + m_locale +
                      QLatin1Char('/') + QLatin1String(item_) +
                      QStringLiteral("/cat/") + m_category);
  u.setPath(u.path() + query + filter_);
//  myLog() << "Reading item names from" << (query + filter_);

  auto job = KIO::storedGet(u, KIO::NoReload, KIO::HideProgressInfo);
  const auto data = colnectLimiter().execJob(job) ? job->data() : QByteArray();

  QJsonParseError jsonError;
  QJsonDocument doc = QJsonDocument::fromJson(data, &jsonError);
  if(doc.isNull()) {
    myDebug() << "null JSON document in colnect results:" << jsonError.errorString();
    return;
  }
  QJsonArray resultList = doc.array();
  if(resultList.isEmpty()) {
    myDebug() << "no item name results";
    return;
  }
  QHash<int, QString> itemNames;
  for(int i = 0; i < resultList.size(); ++i) {
    // an array of arrays, first value is id, second is name
    const QJsonArray values = resultList.at(i).toArray();
    if(values.size() > 2) {
      itemNames.insert(values.at(0).toInt(), values.at(1).toString());
    }
  }
  m_itemNames.insert(item_, itemNames);
}

ColnectFetcher::ConfigWidget::ConfigWidget(QWidget* parent_, const ColnectFetcher* fetcher_)
    : Fetch::ConfigWidget(parent_) {
  QGridLayout* l = new QGridLayout(optionsWidget());
  l->setSpacing(4);
  l->setColumnStretch(1, 10);

  int row = -1;

  QLabel* label = new QLabel(i18n("Language: "), optionsWidget());
  l->addWidget(label, ++row, 0);
  m_langCombo = new GUI::ComboBox(optionsWidget());

#define LANG_ITEM(CY, ISO) \
  m_langCombo->addItem(QIcon(new KCountryFlagEmojiIconEngine(QStringLiteral(CY))), \
                       KLanguageName::nameForCode(QStringLiteral(ISO)),            \
                       QStringLiteral(ISO));
  LANG_ITEM("us", "en");
  LANG_ITEM("fr", "fr");
  LANG_ITEM("de", "de");
  LANG_ITEM("es", "es");
#undef LANG_ITEM

  // instead of trying to include all possible languages offered by Colnect
  // allow the user to enter it
  m_langCombo->setEditable(true);
  QRegularExpression rx(QStringLiteral("\\w\\w")); // only 2 characters
  QRegularExpressionValidator* val = new QRegularExpressionValidator(rx, this);
  m_langCombo->setValidator(val);

  void (GUI::ComboBox::* activatedInt)(int) = &GUI::ComboBox::activated;
  connect(m_langCombo, activatedInt, this, &ConfigWidget::slotSetModified);
  connect(m_langCombo, activatedInt, this, &ConfigWidget::slotLangChanged);
  l->addWidget(m_langCombo, row, 1);
  label->setBuddy(m_langCombo);

  label = new QLabel(i18n("&Image size: "), optionsWidget());
  l->addWidget(label, ++row, 0);
  m_imageCombo = new GUI::ComboBox(optionsWidget());
  m_imageCombo->addItem(i18n("No Image"), NoImage);
  m_imageCombo->addItem(i18n("Small Image"), SmallImage);
  m_imageCombo->addItem(i18n("Large Image"), LargeImage);
  connect(m_imageCombo, activatedInt, this, &ConfigWidget::slotSetModified);
  l->addWidget(m_imageCombo, row, 1);
  label->setBuddy(m_imageCombo);

  label = new QLabel(i18n("Country code: "), optionsWidget());
  l->addWidget(label, ++row, 0);
  m_countryEdit = new GUI::LineEdit(optionsWidget());
  connect(m_countryEdit, &QLineEdit::textChanged, this, &ConfigWidget::slotSetModified);
  l->addWidget(m_countryEdit, row, 1);
  label->setBuddy(m_countryEdit);

  l->setRowStretch(++row, 10);

  // now add additional fields widget
  addFieldsWidget(ColnectFetcher::allOptionalFields(), fetcher_ ? fetcher_->optionalFields() : QStringList());

  if(fetcher_) {
    bool success = m_langCombo->setCurrentData(fetcher_->m_locale);
    // a user-entered iso code might not be in the data list, insert it if not
    if(!success) {
      m_langCombo->addItem(fetcher_->m_locale, fetcher_->m_locale);
      m_langCombo->setCurrentIndex(m_langCombo->count()-1);
    }
    m_imageCombo->setCurrentData(fetcher_->m_imageSize);
    m_countryEdit->setText(fetcher_->m_countryCode);
  }
}

void ColnectFetcher::ConfigWidget::saveConfigHook(KConfigGroup& config_) {
  QString lang = m_langCombo->currentData().toString();
  if(lang.isEmpty()) {
    // might be user-entered
    lang = m_langCombo->currentText();
  }
  config_.writeEntry("Locale", lang);

  const int n = m_imageCombo->currentData().toInt();
  config_.writeEntry("Image Size", n);
  config_.writeEntry("Country", m_countryEdit->text().trimmed());
}

QString ColnectFetcher::ConfigWidget::preferredName() const {
  return QStringLiteral("Colnect (%1)").arg(m_langCombo->currentText());
}

void ColnectFetcher::ConfigWidget::slotLangChanged() {
  Q_EMIT signalName(preferredName());
}
