#include "bleaudit.h"
#include <NimBLEDevice.h>
#include <vector>

static std::vector<BaDev>         devs_;
static std::vector<NimBLEAddress> addrs_;
static std::vector<BaRow>         rows_;
static NimBLEClient              *client_ = nullptr;
static bool                       enc_ = false, authn_ = false, bonded_ = false;
static char                       err_[48] = "";

void baudScan(int ms)
{
    devs_.clear();
    addrs_.clear();
    NimBLEScan *s = NimBLEDevice::getScan();
    if (!s) return;
    s->setActiveScan(true);                      // send scan requests to pull scan-response data
    NimBLEScanResults res = s->getResults(ms, false);
    int n = res.getCount();
    for (int i = 0; i < n && (int)devs_.size() < 24; i++) {
        const NimBLEAdvertisedDevice *d = res.getDevice(i);
        if (!d) continue;
        BaDev bd{};
        NimBLEAddress a = d->getAddress();
        memcpy(bd.mac, a.getVal(), 6);
        std::string nm = d->getName();
        snprintf(bd.name, sizeof(bd.name), "%s", nm.c_str());
        bd.rssi = d->getRSSI();
        devs_.push_back(bd);
        addrs_.push_back(a);
    }
    s->setActiveScan(false);                     // leave the shared scanner back in passive mode
    s->clearResults();
}

int  baudDevCount() { return (int)devs_.size(); }

bool baudDev(int i, BaDev &d)
{
    if (i < 0 || i >= (int)devs_.size()) return false;
    d = devs_[i];
    return true;
}

bool baudConnect(int i)
{
    if (i < 0 || i >= (int)addrs_.size()) { snprintf(err_, sizeof(err_), "bad index"); return false; }
    rows_.clear();
    enc_ = authn_ = bonded_ = false;
    err_[0] = 0;

    if (!client_) client_ = NimBLEDevice::createClient();
    if (!client_) { snprintf(err_, sizeof(err_), "no client"); return false; }

    if (!client_->connect(addrs_[i])) { snprintf(err_, sizeof(err_), "connect failed"); return false; }

    NimBLEConnInfo info = client_->getConnInfo();
    enc_    = info.isEncrypted();
    authn_  = info.isAuthenticated();
    bonded_ = info.isBonded();

    const std::vector<NimBLERemoteService *> &svcs = client_->getServices(true);
    for (auto *svc : svcs) {
        if ((int)rows_.size() >= 64) break;
        BaRow r{};
        r.kind = 0;
        snprintf(r.text, sizeof(r.text), "%s", svc->getUUID().toString().c_str());
        rows_.push_back(r);
        const std::vector<NimBLERemoteCharacteristic *> &chs = svc->getCharacteristics(true);
        for (auto *ch : chs) {
            if ((int)rows_.size() >= 64) break;
            char props[8]; int k = 0;
            if (ch->canRead())                             props[k++] = 'R';
            if (ch->canWrite() || ch->canWriteNoResponse()) props[k++] = 'W';
            if (ch->canNotify())                           props[k++] = 'N';
            if (ch->canIndicate())                         props[k++] = 'I';
            props[k] = 0;
            BaRow r2{};
            r2.kind = 1;
            snprintf(r2.text, sizeof(r2.text), "%s [%s]", ch->getUUID().toString().c_str(), props);
            rows_.push_back(r2);
        }
    }
    return true;
}

void baudDisconnect()
{
    if (client_ && client_->isConnected()) client_->disconnect();
}

bool baudConnected() { return client_ && client_->isConnected(); }

void baudSecurity(bool &enc, bool &authn, bool &bonded) { enc = enc_; authn = authn_; bonded = bonded_; }

int  baudRowCount() { return (int)rows_.size(); }

bool baudRow(int i, BaRow &r)
{
    if (i < 0 || i >= (int)rows_.size()) return false;
    r = rows_[i];
    return true;
}

const char *baudErr() { return err_; }
