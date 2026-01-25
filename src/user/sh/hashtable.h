#ifndef HASHTABLE_H
#define HASHTABLE_H
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include "mymalloc.h"

typedef struct Entry {
    char *key;
    void *value;
    struct Entry *next;
} Entry;

typedef struct HashTable {
    Entry **buckets;
    size_t nbuckets;
} HashTable;


static uint64_t hash_str(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

HashTable* hash_init(size_t nbuckets) {
    HashTable* ht = Malloc(sizeof(HashTable));
    ht->nbuckets = nbuckets;
    ht->buckets = (Entry**) Malloc(nbuckets * sizeof(Entry*));
    memset(ht->buckets, 0, nbuckets * sizeof(Entry*));
    return ht;
}

Entry* hash_get(HashTable *ht, const char *key) {
    size_t i = hash_str(key) % ht->nbuckets;
    // printf("%zu\n", i);
    assert(ht->buckets != NULL);
    assert(ht->buckets[i] != NULL);
    for (Entry *e = ht->buckets[i]; e; e = e->next){
        if (e == NULL) {
            // printf("no entry");
            return NULL;
        }
        if (strcmp(e->key, key) == 0){
            // printf("found entry %p, %s => %s\n", e, e->key, e->value);
            return e;
        }
    }
    return NULL;
}

void hash_set(HashTable *ht, const char *key, const char *value) {
    // // printf("hash_set %s => %s\n", key, value);
    size_t i = hash_str(key) % ht->nbuckets;

    for (Entry *e = ht->buckets[i]; e; e = e->next) {
        if (strcmp(e->key, key) == 0) {
            Free(e->value);
            e->value = Strdup(value);
            return;
        }
    }

    Entry *e = Malloc(sizeof(Entry));
    e->key = Strdup(key);
    e->value = Strdup(value);
    e->next = ht->buckets[i];
    ht->buckets[i] = e;
}


void hash_del(HashTable *ht, const char *key) {
    size_t i = hash_str(key) % ht->nbuckets;
    Entry **p = &ht->buckets[i];

    while (*p) {
        if (strcmp((*p)->key, key) == 0) {
            Entry *dead = *p;
            *p = dead->next;
            Free(dead->key);
            Free(dead->value);
            Free(dead);
            return;
        }
        p = &(*p)->next;
    }
}


#endif
