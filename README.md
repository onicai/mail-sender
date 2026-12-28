# mail-sender: the canister that sends the mail of our managed deployments

onicai runs mail servers ([email-canister](https://github.com/onicai/email-canister)) for customers. All of them send through this one canister, which calls Amazon SES itself, with HTTPS outcalls. No program of ours runs at Amazon.

- A mail server calls `relaySend` with one mail. The network proves which canister calls, so it needs no key.
- The canister checks the customer, the domain and the limits, signs the request and calls SES once, by one node of the network.
- It answers `sent`, `rejected`, `later` (certainly not sent, ask again), or `sending` while it is under way or in doubt. After an hour in doubt it is `unknown`.
- A mail's content is only in the call that brings it. It is never stored or logged.

The methods are in [src/mail-sender.did](src/mail-sender.did).

## Who may send for a domain

A mail server may send for a domain when all of these hold. The canister looks when the mail server asks, and each day.

1. **It is a customer:** a controller added it with `set_customer`, or the manager says that it is one of our deployments. One that the manager gives up may not send, but stays in the list: a stop still holds when it comes back.
2. **The domain names it:** `https://<domain>/.well-known/ic-smtp-canister-id` holds its id. All nodes of the network read the file and must agree. When it names another mail server, sending stops at once; when it is gone or can't be read, after 3 days.
3. **The three DKIM records are there,** and Amazon found them.

The other records are only advised. After 30 days without a reason to stay, the domain's place at Amazon is deleted. So never use the canister's account at Amazon for a domain that was set up there by hand and that a mail server also asks for.

## Reports and alarms

Each minute the canister reads Amazon's reports from a queue. Without mail for a day it reads every 10 minutes.

- **The mail server hears** of a bounce, a complaint, a mail that Amazon refused later, and a mail in doubt that did leave. We try for 7 days.
- **A customer is paused** after 5 hard bounces in 7 days that are more than 5% of its recipients, or after 2 complaints. The numbers are settings. A complaint about a mail that is more than 8 days old is not seen, as we know nothing of that mail any more. A person of us looks into it and uses `allow_sending`.
- **An alarm goes out as a mail** to `alarm_to`, and into the log: a customer is paused, Amazon reviews or stops our account, a mail went twice, Amazon sent no report on a mail within the hour, few cycles, the key is due. The same alarm comes once a day at most; a second pause of a customer is a new one. While nothing can go out, that is in the log and in `status`; the mail about it comes when sending goes on, within a week. An emergency stop of all customers holds back no alarm.

The addresses of a bounce or a complaint are kept until the mail server took the report, 7 days at most. No other address from a mail is ever stored.

## What it promises, and what it can't

- **Our code sends a mail once.** After a timeout or an unclear answer of Amazon it never tries again, and no other mail leaves until a small question to Amazon is answered. When Amazon clearly refuses a mail for now, such as when it is too busy, the mail server hears "later" and may ask again.
- **A mail can still go twice, rarely.** When a connection fails, the network's own code repeats the request.
- **One node sees each request and gives the answer.** It could read the mail and lie about the answer, also so that a mail goes twice. It could also invent a bounce or a complaint, and enough of those pause a customer: look at Amazon's own numbers before `allow_sending`. It never sees the key, only a signature that is good for this request and a few minutes.
- **The key to Amazon is in the canister's memory.** No method gives it back, and it is in no log or error text. On its way in, the network's entry server and the nodes of the subnet can read it. The canister's controllers could reach it with other code or a snapshot, and so could whoever breaks into a node of the subnet.

## The code

| File                 | What                                                              |
| -------------------- | ----------------------------------------------------------------- |
| `src/methods.cpp`    | The controllers' methods                                          |
| `src/mails.cpp`      | `relaySend`, and what each answer of Amazon means                 |
| `src/customers.cpp`  | Who may send, and how much                                        |
| `src/domains.cpp`    | `relayDomain`, and the daily look at each domain                  |
| `src/ses.cpp`        | A domain's and a customer's place at Amazon                       |
| `src/site.cpp`       | The file on a domain that names its mail server                   |
| `src/dns.cpp`        | DNS records, over HTTPS                                           |
| `src/gate.cpp`       | When nothing may leave: the emergency stop, and trouble at Amazon |
| `src/keys.cpp`       | The keys to Amazon. The only file that reads a secret             |
| `src/queue.cpp`      | The queue at Amazon with its reports                              |
| `src/reports.cpp`    | What Amazon reports, pausing, and telling the mail servers        |
| `src/alarms.cpp`     | What we must hear about, as a mail                                |
| `src/aws.cpp`        | One signed request                                                |
| `src/outcall.cpp`    | The one place that calls out over HTTPS                           |
| `src/sigv4.cpp`      | Amazon's signature                                                |
| `src/settings.cpp`   | What a controller can change, and the values at the start         |
| `src/database.cpp`   | SQLite in stable memory                                           |

`src/sql.*`, `src/sqlite_vfs.c`, `src/sha256.*` and `vendor/sqlite3` come from email-canister.

## Working on it

- Everything goes through a pull request. CI ([cicd.yml](.github/workflows/cicd.yml)) runs all checks and tests.
- A fix comes with a test that fails without it.
- `make all-static` formats and lints. `make build-all`, `make test-native` and `make test-canister` build and test; the last one needs `icp network start -d` and a test identity.
- The tests never call Amazon. `mock-aws/` stands in, and the only keys are those of Amazon's published examples.
- The log never has an address, a subject, a part of a mail or a key. `native/test_mails.cpp` and `test/test_secret.py` check it.

## The mock of AWS

`mock-aws/` stands in for SES v2, the queue with SES's reports, DNS over HTTPS and the websites of the customers' domains.

```bash
make mock-aws MOCK_ARGS="--mail-server <canister id of the mail server>"
```

- **The page** at `http://localhost:8580/` shows each mail that Amazon would have got, and sets what goes wrong with the next ones: refused, too busy, failed, no answer before or after it took the mail, the request twice; bounces and complaints; reports twice, late or never; the account paused or suspended. Tests set the same with `Mock.change`, and programs with `POST /mock/settings`.
- **It checks each request** with [botocore](https://github.com/boto/botocore), Amazon's own client: the signature, and every field against Amazon's description of the call. It gives only the rights in `mock-aws/policy.json`, and refuses the unknown domains, file types, sizes and quotas that SES refuses.
- **SES's test addresses** work as at Amazon: `bounce@`, `complaint@`, `ooto@`, `suppressionlist@` and `success@simulator.amazonses.com`.

**The installed canister can't talk to a mock.** Amazon's address is fixed in the code, and no setting changes it. Only a test build can be led elsewhere, with `dev_server`, which is not compiled into the normal build. `test/test_wasm_exports.py` checks on CI that the normal wasm has no such method and doesn't name one.

**What the mock can't show:**

- the exact errors of Amazon where its documentation doesn't name them: a tenant without its domain, and the order in which SES checks things;
- how the network reaches Amazon's servers, and how long they take;
- whether other mail providers accept the mail, the DKIM signature on it, and real bounces;
- Amazon's own judgement: the way out of the sandbox, reviews and pauses;
- what a report's real delay and order are, and the settings of the queue at Amazon.

## Smoke test

A real mail server ([email-canister](https://github.com/onicai/email-canister)) and its webmail send through this canister to the mock, all on a local network. Put three files from CI's runs in one folder:

- `mail-sender-test.wasm`, from this repository's artifact `mail-sender-test` (kept for 14 days);
- `webmail.wasm` and the mail server, from email-canister. Its artifact `build`, on `main`, has the real mail server, `email-canister.wasm`. After a "later" it waits 10 minutes or more, so `make smoke-check` takes about half an hour with it. It also looks up `shop.example` on the internet, but changes nothing there. Its artifact `email-canister-test-wasms` (kept for 3 days) has `email-canister-test.wasm`, which waits seconds.

```bash
make smoke WASMS=<folder>
```

It says what to open: you sign in to the webmail, write mails, and see them arrive on the mock's page. `make smoke-check WASMS=<folder>` does the same by itself: a mail arrives, one bounces, one waits while Amazon is busy and then goes once, and one without an answer is not sent again.

A mail that Amazon got no chance to answer stays in doubt and is never sent again by our code. So with the mock down, the first mail shows "sending", and only those after it wait and leave later.

## Installing

Take the wasm of the `reproducible-build` job of `main`'s last run, and compare its SHA-256 with a build of your own (`make docker-build`). Only the build without the `dev_` methods is ever installed.

1. Create the canister on the confidential subnet, with only our controllers, and leave the visibility of its log, status and snapshots at "controllers".
2. Install the wasm. It takes no argument. Nothing can be sent yet.
3. Read `get_settings`, change what is needed and give the whole record to `set_settings`: the region, our account's number, the configuration set and the queue at Amazon, the addresses for alarms, and the manager's id once it is there. Without the number and the configuration set no domain gets ready. After a change of the region or the number, every domain needs new DNS records. What the canister made at the old place stays there: delete those identities and tenants at Amazon by hand.
4. Hand in the key: `scripts/hand-in-key.sh <canister id> <identity>`. It asks for the key at the keyboard, so that the secret is in no file, no command line and no history.
5. Look at `status`.

**A new key, every 3 months:** make the second key in the AWS console and hand it in the same way. When the script says that it is in use, take the old one away with `remove_key`, and delete it in the console.

**Emergency stop:** `stop_sending(null, "why")` for all, `stop_sending(opt principal "...", "why")` for one mail server, and `allow_sending` to go on.

## License

MIT, see [LICENSE](LICENSE). SQLite in `vendor/sqlite3/` is in the public domain.
