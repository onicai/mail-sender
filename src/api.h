// The methods of mail-sender.did, and the canister's entry points

#pragma once

#include "wasm_symbol.h"

void canister_init() WASM_SYMBOL_EXPORTED("canister_init");
void canister_post_upgrade() WASM_SYMBOL_EXPORTED("canister_post_upgrade");
void canister_inspect_message()
    WASM_SYMBOL_EXPORTED("canister_inspect_message");

// For mail servers
void relaySend() WASM_SYMBOL_EXPORTED("canister_update relaySend");
void relayDomain() WASM_SYMBOL_EXPORTED("canister_update relayDomain");

// For controllers
void set_key() WASM_SYMBOL_EXPORTED("canister_update set_key");
void test_key() WASM_SYMBOL_EXPORTED("canister_update test_key");
void remove_key() WASM_SYMBOL_EXPORTED("canister_update remove_key");
void set_settings() WASM_SYMBOL_EXPORTED("canister_update set_settings");
void set_customer() WASM_SYMBOL_EXPORTED("canister_update set_customer");
void remove_customer() WASM_SYMBOL_EXPORTED("canister_update remove_customer");
void stop_sending() WASM_SYMBOL_EXPORTED("canister_update stop_sending");
void allow_sending() WASM_SYMBOL_EXPORTED("canister_update allow_sending");
void get_settings() WASM_SYMBOL_EXPORTED("canister_query get_settings");
void status() WASM_SYMBOL_EXPORTED("canister_query status");
void customers_list() WASM_SYMBOL_EXPORTED("canister_query customers");
void domains_list() WASM_SYMBOL_EXPORTED("canister_query domains");
void mails_list() WASM_SYMBOL_EXPORTED("canister_query mails");
void log_lines() WASM_SYMBOL_EXPORTED("canister_query log");

// For the network, about what our calls out get back
void agree() WASM_SYMBOL_EXPORTED("canister_query agree");

#ifdef MAIL_SENDER_TEST_HOOKS
// Test builds only (build/mail-sender-test.wasm)
void dev_server() WASM_SYMBOL_EXPORTED("canister_update dev_server");
void dev_domain() WASM_SYMBOL_EXPORTED("canister_update dev_domain");
void dev_work() WASM_SYMBOL_EXPORTED("canister_update dev_work");
void dev_clock() WASM_SYMBOL_EXPORTED("canister_update dev_clock");
#endif
