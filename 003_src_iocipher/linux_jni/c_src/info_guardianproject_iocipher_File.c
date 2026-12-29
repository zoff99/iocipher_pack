/*
 *  Licensed to the Apache Software Foundation (ASF) under one or more
 *  contributor license agreements.  See the NOTICE file distributed with
 *  this work for additional information regarding copyright ownership.
 *  The ASF licenses this file to You under the Apache License, Version 2.0
 *  (the "License"); you may not use this file except in compliance with
 *  the License.  You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#define _GNU_SOURCE

#define LOG_TAG "File"

#include <jni.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifndef __MINGW32__
# include <sys/vfs.h>
#endif
#include <time.h>
#include <unistd.h>
#include <utime.h>

#include "JNIHelp.h"
#include "JniConstants.h"
#include "ScopedPrimitiveArray.h"
#include "ScopedUtfChars.h"
#include "readlink.h"
#include "toStringArray.h"
#include "sqlfs.h"

#ifdef __MINGW32__
typedef off64_t sqlfs_off_t;
typedef struct _stat64 sqlfs_stat;
bool realpath_wrapper(const char* path, char** resolved);
#else
typedef off_t sqlfs_off_t;
typedef struct stat sqlfs_stat;
#endif

/* right now, we use a single global virtual file system so we don't
 * have to map the structs sqlfs_t and sqlite3 to Java code */
extern sqlfs_t *sqlfs;

// from fuse.h
typedef int(* fuse_fill_dir_t )(void *buf, const char *name, const sqlfs_stat *stbuf, sqlfs_off_t off);

static jstring File_readlink(JNIEnv* env, jclass cls, jstring javaPath) {
    const char* path = (*env)->GetStringUTFChars(env, javaPath, NULL);
    if (path == NULL) {
        return NULL;
    }

    char result[PATH_MAX];
#ifdef __MINGW32__
    ssize_t len = -1;
#else
    ssize_t len = readlink(path, result, sizeof(result) - 1);
#endif
    (*env)->ReleaseStringUTFChars(env, javaPath, path);

    if (len == -1) {
        jniThrowIOException(env, errno);
        return NULL;
    }

    result[len] = '\0';
    return (*env)->NewStringUTF(env, result);
}

static jstring File_realpath(JNIEnv* env, jclass cls, jstring javaPath) {
    const char* path = (*env)->GetStringUTFChars(env, javaPath, NULL);
    if (path == NULL) {
        return NULL;
    }

    char resolved[PATH_MAX];
    memset(resolved, 0, PATH_MAX);
#ifdef __MINGW32__
    char* result = NULL;
    bool res1 = realpath_wrapper(path, (char **)&resolved);
    if (res1 == true)
    {
        // Can we use a stack allocated string here? or do we need to strdup() it first?
        // NewStringUTF() make a utf-16 copy for java. so i think it's ok like this
        result = resolved;
    }
#else
    char* result = realpath(path, resolved);
#endif
    (*env)->ReleaseStringUTFChars(env, javaPath, path);

    if (result == NULL) {
        jniThrowIOException(env, errno);
        return NULL;
    }

    return (*env)->NewStringUTF(env, result);
}

static jlong File_lastModifiedImpl(JNIEnv* env, jclass cls, jstring javaPath) {
    const char* path = (*env)->GetStringUTFChars(env, javaPath, NULL);
    if (path == NULL) {
        return JNI_FALSE;
    }
    sqlfs_stat sb;
    int result = sqlfs_proc_getattr(0, path, &sb);
    (*env)->ReleaseStringUTFChars(env, javaPath, path);

    // the Java API wants 0 if the file does not exist
    if (result != 0)
    {
        return 0;
    }

    /* "long" has only 32 bits on Windows, but jlong always has 64 bits */
    return (jlong)sb.st_mtime * 1000;
}

static jboolean File_setLastModifiedImpl(JNIEnv* env, jclass cls, jstring javaPath, jlong ms) {
    const char* path = (*env)->GetStringUTFChars(env, javaPath, NULL);
    if (path == NULL) {
        return JNI_FALSE;
    }

    jboolean result = JNI_FALSE;
    sqlfs_stat sb;
    if (sqlfs_proc_getattr(0, path, &sb) == 0)
    {
        // We want to preserve the access time.
        struct utimbuf times;
        times.actime = sb.st_atime;
        times.modtime = (time_t)(ms / 1000);

        // On 32 bit Android time_t can not store times after the year 2038.
        // Then return false, and do not store a wrong time.
        if ((jlong)times.modtime == ms / 1000)
        {
            if (sqlfs_proc_utime(0, path, &times) == 0)
            {
                result = JNI_TRUE;
            }
        }
    }

    (*env)->ReleaseStringUTFChars(env, javaPath, path);

    return result;
}

typedef struct {
    char** entries;
    int count;
    int capacity;
    int out_of_memory; // 1 if at least one name could not be stored
} DirEntries;

/* FUSE filler() function for use with the FUSE style readdir() that
 * libsqlfs provides.  Note: this function only ever expects statp to
 * be NULL and off to be 0.  buf is DirEntries */
static int fill_dir(void *buf, const char *name, const sqlfs_stat *statp, sqlfs_off_t off) {
    DirEntries *entries = (DirEntries*) buf;
    if(statp != NULL)
        LOGE("File.listImpl() fill_dir always expects statp to be NULL");
    if(off != 0)
        LOGE("File.listImpl() fill_dir always expects off to be 0");

    if (entries->count >= entries->capacity) {
        int new_capacity = entries->capacity * 2;
        char** new_entries = realloc(entries->entries, new_capacity * sizeof(char*));
        if (new_entries == NULL) {
            entries->out_of_memory = 1;
            return 1;  // Error
        }
        entries->entries = new_entries;
        entries->capacity = new_capacity;
    }

    entries->entries[entries->count] = strdup(name);
    if (entries->entries[entries->count] == NULL) {
        entries->out_of_memory = 1;
        return 1;  // Error
    }
    entries->count++;

    return 0;
}

static jboolean File_isDirectoryImpl(JNIEnv* env, jclass cls, jstring javaPath) {
    const char* path = (*env)->GetStringUTFChars(env, javaPath, NULL);
    if (path == NULL) {
        return JNI_FALSE;
    }

    jboolean result = sqlfs_is_dir(0, path);

    (*env)->ReleaseStringUTFChars(env, javaPath, path);

    return result;
}

static jobjectArray File_listImpl(JNIEnv* env, jclass cls, jstring javaPath) {
    const char* path = (*env)->GetStringUTFChars(env, javaPath, NULL);
    if (path == NULL) {
        return NULL;
    }

    DirEntries entries = {NULL, 0, 16, 0};
    // using FUSE readdir in old getdir() style which gives us the whole thing at once
    entries.entries = malloc(entries.capacity * sizeof(char*));
    if (entries.entries == NULL) {
        (*env)->ReleaseStringUTFChars(env, javaPath, path);
        return NULL;
    }

    int error = sqlfs_proc_readdir(0, path, (void *)&entries, (fuse_fill_dir_t)fill_dir, 0, NULL);

    (*env)->ReleaseStringUTFChars(env, javaPath, path);

    if ((error != 0) || (entries.out_of_memory != 0))
    {
        // The list may be incomplete, so do not return it.
        // The Java API wants null if a directory can not be listed.
        for (int i = 0; i < entries.count; i++)
        {
            free(entries.entries[i]);
        }
        free(entries.entries);
        return NULL;
    }

    // filter "." and ".." from list of entries
    // Translate the intermediate form into a Java String[].
    int filtered_count = 0;
    for (int i = 0; i < entries.count; i++) {
        if (strcmp(entries.entries[i], ".") != 0 && strcmp(entries.entries[i], "..") != 0) {
            entries.entries[filtered_count++] = entries.entries[i];
        } else {
            free(entries.entries[i]);
        }
    }
    entries.count = filtered_count;

    // Convert to Java String array
    jobjectArray result = (*env)->NewObjectArray(env, entries.count, 
        (*env)->FindClass(env, "java/lang/String"), NULL);

    for (int i = 0; i < entries.count; i++) {
        jstring str = (*env)->NewStringUTF(env, entries.entries[i]);
        (*env)->SetObjectArrayElement(env, result, i, str);
        (*env)->DeleteLocalRef(env, str);
        free(entries.entries[i]);
    }

    free(entries.entries);

    return result;
}

static JNINativeMethod sMethods[] = {
    {"isDirectoryImpl", "(Ljava/lang/String;)Z", (void *)File_isDirectoryImpl},
    {"listImpl", "(Ljava/lang/String;)[Ljava/lang/String;", (void *)File_listImpl},
    {"readlink", "(Ljava/lang/String;)Ljava/lang/String;", (void *)File_readlink},
    {"realpath", "(Ljava/lang/String;)Ljava/lang/String;", (void *)File_realpath},
    {"lastModifiedImpl", "(Ljava/lang/String;)J", (void *)File_lastModifiedImpl},
    {"setLastModifiedImpl", "(Ljava/lang/String;J)Z", (void *)File_setLastModifiedImpl},
};

int register_info_guardianproject_iocipher_File(JNIEnv* env) {
    jclass cls = (*env)->FindClass(env, "info/guardianproject/iocipher/File");
    if (cls == NULL) {
        LOGE("Can't find info/guardianproject/iocipher/File\n");
        return -1;
    }
    return (*env)->RegisterNatives(env, cls, sMethods, sizeof(sMethods)/sizeof(sMethods[0]));
}

