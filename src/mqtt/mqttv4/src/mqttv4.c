#include "mqttv4.h"
#include "avd_settings.h"

/*
 * Just a quick disclaimer.
 * This code is ugly and it is the result of some testing
 * and madness with the MQTT.
 *
 * It will be probably re-written from the ground-up to
 * handle more configurations, messages and callbacks.
 *
 * Warning: No clean exit.
 *
 * Crypto
 */

volatile sig_atomic_t run = 1;

mqtt_conf_t conf;
mqttv4_conf_t mqttv4_conf;

static void init_mqttv4_config();
static void handle_config(const char *key, const char *value);

/* network_services.mqtt of system.json (true/false, read as yes/no): the MQTT of system.conf */
static void handle_network_services(const char *key, const char *value)
{
    if (strcmp(key, "mqtt") == 0)
        handle_config("enable", value);
}

files_thread filesThread[3];

int files_delay = 70;        // Wait for xx seconds before search for mp4 files
int files_max_events = 50;   // Number of files reported in the message

extern char *ipc_cmd_params[][2];
int dont_loop = 0;

int gmt;

int get_thread_index(int state)
{
    int i;
    int ret = -1;
    time_t tmpTimeStart;

    time(&tmpTimeStart);
    for (i = 0; i < 3; i++) {
        if (state == filesThread[i].running)
            return i;
    }

    return ret;
}

void *send_files_list(void *arg)
{
    char topic[128];
    mqtt_msg_t msg;
    files_thread *ft = (files_thread *) arg;

    sleep(files_delay);

    fprintf(stderr, "SENDING FILES LIST\n");

    memset(ft->output, '\0', sizeof(ft->output));
    if (getMp4Files(ft->output, gmt, files_max_events, ft->timeStart, ft->timeStop) == 0) {
        msg.msg=ft->output;
        msg.len=strlen(msg.msg);
        msg.topic=topic;

        snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, mqttv4_conf.topic_motion_files);

        mqtt_send_message(&msg, conf.retain_motion_files);
    }
    ft->timeStart = 0;
    ft->timeStop = 0;
    ft->running = TH_AVAILABLE;

    fprintf(stderr, "Thread exiting\n");
    pthread_exit(NULL);
}

void callback_motion_start(void *arg)
{
    char topic[128];
    char cmd[128];
    char bufferFile[L_tmpnam];
    FILE *fImage;
    long int sz;
    char *bufferImage;
    mqtt_msg_t msg;
    int ti;

    fprintf(stderr, "CALLBACK MOTION START\n");

    ti = get_thread_index(TH_AVAILABLE);
    fprintf(stderr, "Thread %d available\n", ti);
    if (ti >= 0 ) {
        time(&filesThread[ti].timeStart);
        filesThread[ti].running = TH_WAITING;
    }

    // Send start message
    msg.msg=mqttv4_conf.motion_start_msg;
    msg.len=strlen(msg.msg);
    msg.topic=topic;

    snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, mqttv4_conf.topic_motion);

    mqtt_send_message(&msg, conf.retain_motion);

    if (strcmp(EMPTY_TOPIC, mqttv4_conf.topic_motion_image) != 0) {
        // Send image
        fprintf(stderr, "Wait %.1f seconds and take a snapshot\n", mqttv4_conf.motion_image_delay);
        tmpnam(bufferFile);
        snprintf(cmd, sizeof(cmd), "%s > %s", MQTTV4_SNAPSHOT, bufferFile);
        usleep((unsigned int) (mqttv4_conf.motion_image_delay * 1000.0 * 1000.0));
        system(cmd);

        fImage = fopen(bufferFile, "r");
        if (fImage == NULL) {
            fprintf(stderr, "Cannot open image file\n");
            remove(bufferFile);
            return;
        }
        fseek(fImage, 0L, SEEK_END);
        sz = ftell(fImage);
        fseek(fImage, 0L, SEEK_SET);

        bufferImage = (char *) malloc(sz * sizeof(char));
        if (bufferImage == NULL) {
            fprintf(stderr, "Cannot allocate memory\n");
            fclose(fImage);
            remove(bufferFile);
            return;
        }
        if (fread(bufferImage, 1, sz, fImage) != sz) {
            fprintf(stderr, "Cannot read image file\n");
            free(bufferImage);
            fclose(fImage);
            remove(bufferFile);
            return;
        }

        msg.msg=bufferImage;
        msg.len=sz;
        msg.topic=topic;

        snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, mqttv4_conf.topic_motion_image);

        mqtt_send_message(&msg, conf.retain_motion_image);

        // Clean
        free(bufferImage);
        fclose(fImage);
        remove(bufferFile);
    }
}

void callback_motion_stop(void *arg)
{
    char topic[128];
    mqtt_msg_t msg;
    int ti;
    time_t tmpTimeStop;

    fprintf(stderr, "CALLBACK MOTION STOP\n");

    time(&tmpTimeStop);

    msg.msg=mqttv4_conf.motion_stop_msg;
    msg.len=strlen(msg.msg);
    msg.topic=topic;

    snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, mqttv4_conf.topic_motion);

    mqtt_send_message(&msg, conf.retain_motion);

    ti = get_thread_index(TH_WAITING);
    fprintf(stderr, "Thread %d waiting\n", ti);
    if (ti >= 0 ) {
        if (filesThread[ti].timeStart != 0) {
            filesThread[ti].timeStop = tmpTimeStop;
            filesThread[ti].running = TH_RUNNING;

            fprintf(stderr, "Thread %d starting\n", ti);
            if (pthread_create(&filesThread[ti].thread, NULL, send_files_list, (void *) &filesThread[ti])) {
                filesThread[ti].timeStart = 0;
                filesThread[ti].timeStop = 0;
                filesThread[ti].running = TH_AVAILABLE;
                fprintf(stderr, "An error occured creating thread\n");
            }
            pthread_detach(filesThread[ti].thread);
        } else {
            filesThread[ti].timeStart = 0;
            filesThread[ti].timeStop = 0;
            filesThread[ti].running = TH_AVAILABLE;
        }
    }
}

static void send_event_msg(const char *t, char *text, int retain);

void callback_ai_person_detection(void *arg)
{
    char topic[128];
    char cmd[128];
    char bufferFile[L_tmpnam];
    FILE *fImage;
    long int sz;
    char *bufferImage;
    mqtt_msg_t msg;

    fprintf(stderr, "CALLBACK AI_PERSON_DETECTION\n");

    // No slot of the files list: that one starts and ends with the motion

    // Start message on its own topic
    send_event_msg(mqttv4_conf.topic_ai_person, mqttv4_conf.ai_person_detection_msg, conf.retain_ai_detection);

    if (strcmp(EMPTY_TOPIC, mqttv4_conf.topic_motion_image) != 0) {
        // Send image
        fprintf(stderr, "Wait %.1f seconds and take a snapshot\n", mqttv4_conf.motion_image_delay);
        tmpnam(bufferFile);
        snprintf(cmd, sizeof(cmd), "%s > %s", MQTTV4_SNAPSHOT, bufferFile);
        usleep((unsigned int) (mqttv4_conf.motion_image_delay * 1000.0 * 1000.0));
        system(cmd);

        fImage = fopen(bufferFile, "r");
        if (fImage == NULL) {
            fprintf(stderr, "Cannot open image file\n");
            remove(bufferFile);
            return;
        }
        fseek(fImage, 0L, SEEK_END);
        sz = ftell(fImage);
        fseek(fImage, 0L, SEEK_SET);

        bufferImage = (char *) malloc(sz * sizeof(char));
        if (bufferImage == NULL) {
            fprintf(stderr, "Cannot allocate memory\n");
            fclose(fImage);
            remove(bufferFile);
            return;
        }
        if (fread(bufferImage, 1, sz, fImage) != sz) {
            fprintf(stderr, "Cannot read image file\n");
            free(bufferImage);
            fclose(fImage);
            remove(bufferFile);
            return;
        }

        msg.msg=bufferImage;
        msg.len=sz;
        msg.topic=topic;

        snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, mqttv4_conf.topic_motion_image);

        mqtt_send_message(&msg, conf.retain_motion_image);

        // Clean
        free(bufferImage);
        fclose(fImage);
        remove(bufferFile);
    }
}

void callback_ai_vehicle_detection(void *arg)
{
    char topic[128];
    char cmd[128];
    char bufferFile[L_tmpnam];
    FILE *fImage;
    long int sz;
    char *bufferImage;
    mqtt_msg_t msg;

    fprintf(stderr, "CALLBACK AI_VEHICLE_DETECTION\n");

    // No slot of the files list: that one starts and ends with the motion

    // Start message on its own topic
    send_event_msg(mqttv4_conf.topic_ai_vehicle, mqttv4_conf.ai_vehicle_detection_msg, conf.retain_ai_detection);

    if (strcmp(EMPTY_TOPIC, mqttv4_conf.topic_motion_image) != 0) {
        // Send image
        fprintf(stderr, "Wait %.1f seconds and take a snapshot\n", mqttv4_conf.motion_image_delay);
        tmpnam(bufferFile);
        snprintf(cmd, sizeof(cmd), "%s > %s", MQTTV4_SNAPSHOT, bufferFile);
        usleep((unsigned int) (mqttv4_conf.motion_image_delay * 1000.0 * 1000.0));
        system(cmd);

        fImage = fopen(bufferFile, "r");
        if (fImage == NULL) {
            fprintf(stderr, "Cannot open image file\n");
            remove(bufferFile);
            return;
        }
        fseek(fImage, 0L, SEEK_END);
        sz = ftell(fImage);
        fseek(fImage, 0L, SEEK_SET);

        bufferImage = (char *) malloc(sz * sizeof(char));
        if (bufferImage == NULL) {
            fprintf(stderr, "Cannot allocate memory\n");
            fclose(fImage);
            remove(bufferFile);
            return;
        }
        if (fread(bufferImage, 1, sz, fImage) != sz) {
            fprintf(stderr, "Cannot read image file\n");
            free(bufferImage);
            fclose(fImage);
            remove(bufferFile);
            return;
        }

        msg.msg=bufferImage;
        msg.len=sz;
        msg.topic=topic;

        snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, mqttv4_conf.topic_motion_image);

        mqtt_send_message(&msg, conf.retain_motion_image);

        // Clean
        free(bufferImage);
        fclose(fImage);
        remove(bufferFile);
    }
}

void callback_ai_animal_detection(void *arg)
{
    char topic[128];
    char cmd[128];
    char bufferFile[L_tmpnam];
    FILE *fImage;
    long int sz;
    char *bufferImage;
    mqtt_msg_t msg;

    fprintf(stderr, "CALLBACK AI_ANIMAL_DETECTION\n");

    // No slot of the files list: that one starts and ends with the motion

    // Start message on its own topic
    send_event_msg(mqttv4_conf.topic_ai_animal, mqttv4_conf.ai_animal_detection_msg, conf.retain_ai_detection);

    if (strcmp(EMPTY_TOPIC, mqttv4_conf.topic_motion_image) != 0) {
        // Send image
        fprintf(stderr, "Wait %.1f seconds and take a snapshot\n", mqttv4_conf.motion_image_delay);
        tmpnam(bufferFile);
        snprintf(cmd, sizeof(cmd), "%s > %s", MQTTV4_SNAPSHOT, bufferFile);
        usleep((unsigned int) (mqttv4_conf.motion_image_delay * 1000.0 * 1000.0));
        system(cmd);

        fImage = fopen(bufferFile, "r");
        if (fImage == NULL) {
            fprintf(stderr, "Cannot open image file\n");
            remove(bufferFile);
            return;
        }
        fseek(fImage, 0L, SEEK_END);
        sz = ftell(fImage);
        fseek(fImage, 0L, SEEK_SET);

        bufferImage = (char *) malloc(sz * sizeof(char));
        if (bufferImage == NULL) {
            fprintf(stderr, "Cannot allocate memory\n");
            fclose(fImage);
            remove(bufferFile);
            return;
        }
        if (fread(bufferImage, 1, sz, fImage) != sz) {
            fprintf(stderr, "Cannot read image file\n");
            free(bufferImage);
            fclose(fImage);
            remove(bufferFile);
            return;
        }

        msg.msg=bufferImage;
        msg.len=sz;
        msg.topic=topic;

        snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, mqttv4_conf.topic_motion_image);

        mqtt_send_message(&msg, conf.retain_motion_image);

        // Clean
        free(bufferImage);
        fclose(fImage);
        remove(bufferFile);
    }
}

/* Message text on PREFIX/topic (nothing if the topic is EMPTY_TOPIC) */
static void send_event_msg(const char *t, char *text, int retain)
{
    char topic[128];
    mqtt_msg_t msg;

    if (strcmp(EMPTY_TOPIC, t) == 0) return;
    msg.msg=text;
    msg.len=strlen(text);
    msg.topic=topic;
    snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, t);
    mqtt_send_message(&msg, retain);
}

void callback_baby_crying(void *arg)
{
    char topic[128];
    char cmd[128];
    char bufferFile[L_tmpnam];
    FILE *fImage;
    long int sz;
    char *bufferImage;
    mqtt_msg_t msg;

    fprintf(stderr, "CALLBACK BABY CRYING\n");

    // Start message on its own topic (until 13/12 on topic_motion); no slot of the
    // files list: that one starts and ends with the motion
    send_event_msg(mqttv4_conf.topic_baby_crying, mqttv4_conf.baby_crying_msg, conf.retain_sound_detection);

    if (strcmp(EMPTY_TOPIC, mqttv4_conf.topic_motion_image) != 0) {
        // Send image
        fprintf(stderr, "Wait %.1f seconds and take a snapshot\n", mqttv4_conf.motion_image_delay);
        tmpnam(bufferFile);
        snprintf(cmd, sizeof(cmd), "%s > %s", MQTTV4_SNAPSHOT, bufferFile);
        usleep((unsigned int) (mqttv4_conf.motion_image_delay * 1000.0 * 1000.0));
        system(cmd);

        fImage = fopen(bufferFile, "r");
        if (fImage == NULL) {
            fprintf(stderr, "Cannot open image file\n");
            remove(bufferFile);
            return;
        }
        fseek(fImage, 0L, SEEK_END);
        sz = ftell(fImage);
        fseek(fImage, 0L, SEEK_SET);

        bufferImage = (char *) malloc(sz * sizeof(char));
        if (bufferImage == NULL) {
            fprintf(stderr, "Cannot allocate memory\n");
            fclose(fImage);
            remove(bufferFile);
            return;
        }
        if (fread(bufferImage, 1, sz, fImage) != sz) {
            fprintf(stderr, "Cannot read image file\n");
            free(bufferImage);
            fclose(fImage);
            remove(bufferFile);
            return;
        }

        msg.msg=bufferImage;
        msg.len=sz;
        msg.topic=topic;

        snprintf(topic, sizeof(topic), "%s/%s", mqttv4_conf.mqtt_prefix, mqttv4_conf.topic_motion_image);

        mqtt_send_message(&msg, conf.retain_motion_image);

        // Clean
        free(bufferImage);
        fclose(fImage);
        remove(bufferFile);
    }
}

void callback_sound_detection(void *arg)
{
    fprintf(stderr, "CALLBACK SOUND DETECTION\n");
    send_event_msg(mqttv4_conf.topic_sound_detection, mqttv4_conf.sound_detection_msg, conf.retain_sound_detection);
}

void callback_baby_crying_stop(void *arg)
{
    fprintf(stderr, "CALLBACK BABY CRYING STOP\n");
    send_event_msg(mqttv4_conf.topic_baby_crying, mqttv4_conf.baby_crying_stop_msg, conf.retain_sound_detection);
}

void callback_sound_detection_stop(void *arg)
{
    fprintf(stderr, "CALLBACK SOUND DETECTION STOP\n");
    send_event_msg(mqttv4_conf.topic_sound_detection, mqttv4_conf.sound_detection_stop_msg, conf.retain_sound_detection);
}

/* End of the AI detections (avd, from 16/12): stop message on the topic of the class */
void callback_ai_person_detection_stop(void *arg)
{
    fprintf(stderr, "CALLBACK AI_PERSON_DETECTION STOP\n");
    send_event_msg(mqttv4_conf.topic_ai_person, mqttv4_conf.ai_person_detection_stop_msg, conf.retain_ai_detection);
}

void callback_ai_vehicle_detection_stop(void *arg)
{
    fprintf(stderr, "CALLBACK AI_VEHICLE_DETECTION STOP\n");
    send_event_msg(mqttv4_conf.topic_ai_vehicle, mqttv4_conf.ai_vehicle_detection_stop_msg, conf.retain_ai_detection);
}

void callback_ai_animal_detection_stop(void *arg)
{
    fprintf(stderr, "CALLBACK AI_ANIMAL_DETECTION STOP\n");
    send_event_msg(mqttv4_conf.topic_ai_animal, mqttv4_conf.ai_animal_detection_stop_msg, conf.retain_ai_detection);
}

void callback_command(void *arg)
{
    char topic[128];
    char *key, *value;
    mqtt_msg_t msg;
    IPC_COMMAND_TYPE *cmd_type = (IPC_COMMAND_TYPE *) arg;
    int i;

    fprintf(stderr, "CALLBACK COMMAND\n");

    key = ipc_cmd_params[*cmd_type][0];
    value = ipc_cmd_params[*cmd_type][1];

    // Save the setting in system.json (avd_conf.sh set camera, upper case key).
    // Only the keys that our dispatcher doesn't save itself (it writes the
    // others a few seconds after the change): a save here makes dispatcher
    // reload system.json, which would drop its changes not saved yet.
    if (strcmp(key, "motion_detection") == 0)
    {
        char ukey[64];
        int k;

        for (k = 0; key[k] != '\0' && k < (int) sizeof(ukey) - 1; k++)
            ukey[k] = toupper((unsigned char) key[k]);
        ukey[k] = '\0';
        fprintf(stderr, "Saving setting \"%s\" with value \"%s\" in system.json\n", ukey, value);
        if (avd_settings_set("camera", ukey, value) != 0) {
            fprintf(stderr, "Error saving setting \"%s\" with value \"%s\"\n", ukey, value);
        }
    }

    // Send stat message
    msg.msg=value;
    msg.len=strlen(msg.msg);
    msg.topic=topic;

    snprintf(topic, sizeof(topic), "%s/camera/%s", mqttv4_conf.mqtt_prefix_stat, key);

    mqtt_send_message(&msg, 1);

    if (dont_loop > 0) return;

    if ((strcasecmp("motion_detection", key) == 0) && (strcasecmp("yes", value) == 0)) {
        // Disable all AI detections
        dont_loop = 1;
        i = (int) IPC_CMD_AI_PERSON_DETECTION_OFF;
        callback_command(&i);
        i = (int) IPC_CMD_AI_VEHICLE_DETECTION_OFF;
        callback_command(&i);
        i = (int) IPC_CMD_AI_ANIMAL_DETECTION_OFF;
        callback_command(&i);
        dont_loop = 0;
    } else if (((strcasecmp("ai_person_detection", key) == 0) ||
            (strcasecmp("ai_vehicle_detection", key) == 0) ||
            (strcasecmp("ai_animal_detection", key) == 0)) &&
            (strcasecmp("yes", value) == 0)) {

        // Disable motion detection
        dont_loop = 1;
        i = (int) IPC_CMD_AI_MOTION_DETECTION_OFF;
        callback_command(&i);
        dont_loop = 0;
    }
}

/*
 * int/term signal handler
 */
static void handle_term(int sig)
{
    (void) sig;
    run = 0;
}

/*
 * pipe signal handler
 */
void handle_pipe_signal(int s)
{
    fprintf(stderr, "Pipe Signal Handler\n");
}

int main(int argc, char **argv)
{
    int ret;

    if (argc == 1) {
        gmt = 1;
    } else if (argc == 3) {
        if ((strcmp("-t", argv[1]) == 0) || (strcmp("--time", argv[1]) == 0)) {
            if (strcmp("gmt", argv[2]) == 0) {
                gmt = 1;
            } else if (strcmp("local", argv[2]) == 0) {
                gmt = 0;
            } else {
                printf("Wrong arguments\n");
                exit(EXIT_FAILURE);
            }
        } else {
            printf("Wrong arguments\n");
            exit(EXIT_FAILURE);
        }
    } else {
        printf("Wrong arguments\n");
        exit(EXIT_FAILURE);
    }

    setbuf(stdout, NULL);
    setbuf(stderr, NULL);

    fprintf(stderr, "Starting mqttv4 v%s\n", MQTTV4_VERSION);

    signal(SIGINT,  handle_term);
    signal(SIGTERM, handle_term);
    signal(SIGPIPE, handle_pipe_signal);

    // Init threads struct
    filesThread[0].running = TH_AVAILABLE;
    filesThread[1].running = TH_AVAILABLE;
    filesThread[2].running = TH_AVAILABLE;
    filesThread[0].timeStart = 0;
    filesThread[1].timeStart = 0;
    filesThread[2].timeStart = 0;
    filesThread[0].timeStop = 0;
    filesThread[1].timeStop = 0;
    filesThread[2].timeStop = 0;

    mqtt_init_conf(&conf);
    init_mqttv4_config();
    mqtt_set_conf(&conf);

    if (conf.enable == 1) {
        ret=init_mqtt();
        if(ret!=0)
            exit(EXIT_FAILURE);

        ret=mqtt_connect();
        if(ret!=0)
            exit(EXIT_FAILURE);
    }

    ret=ipc_init();
    if(ret!=0)
        exit(EXIT_FAILURE);

    if (conf.enable == 1) {
        ipc_set_callback(IPC_MSG_MOTION_START, &callback_motion_start);
        ipc_set_callback(IPC_MSG_MOTION_STOP, &callback_motion_stop);
        ipc_set_callback(IPC_MSG_AI_PERSON_DETECTION, &callback_ai_person_detection);
        ipc_set_callback(IPC_MSG_AI_VEHICLE_DETECTION, &callback_ai_vehicle_detection);
        ipc_set_callback(IPC_MSG_AI_ANIMAL_DETECTION, &callback_ai_animal_detection);
        ipc_set_callback(IPC_MSG_BABY_CRYING, &callback_baby_crying);
        ipc_set_callback(IPC_MSG_SOUND_DETECTION, &callback_sound_detection);
        ipc_set_callback(IPC_MSG_BABY_CRYING_STOP, &callback_baby_crying_stop);
        ipc_set_callback(IPC_MSG_SOUND_DETECTION_STOP, &callback_sound_detection_stop);
        ipc_set_callback(IPC_MSG_AI_PERSON_DETECTION_STOP, &callback_ai_person_detection_stop);
        ipc_set_callback(IPC_MSG_AI_VEHICLE_DETECTION_STOP, &callback_ai_vehicle_detection_stop);
        ipc_set_callback(IPC_MSG_AI_ANIMAL_DETECTION_STOP, &callback_ai_animal_detection_stop);
    }
    ipc_set_callback(IPC_MSG_COMMAND, &callback_command);

    while(run)
    {
        if (conf.enable == 1) {
            mqtt_check_connection();
            mqtt_loop();
        }
        usleep(500*1000);
    }

    ipc_stop();
    if (conf.enable == 1) {
        stop_mqtt();
    }

    return 0;
}

/* booleans of system.json are passed as yes/no (avd_settings_read) */
static int is_true(const char *value)
{
    return strcasecmp(value, "yes") == 0 || strcasecmp(value, "true") == 0 || strcmp(value, "1") == 0;
}

static void handle_config(const char *key, const char *value)
{
    int nvalue;

    // Ok, the configuration handling is UGLY, unsafe and repetitive.
    // It should be fixed in the future by writing a better config
    // handler or by just using a library.

    // If you think to have a better implementation.. PRs are welcome!

    if(strcmp(key, "enable")==0)
    {
        if (strcasecmp("yes", value) == 0)
            conf.enable = 1;
        else
            conf.enable = 0;
    }
    else if(strcmp(key, "ip")==0)
    {
        strcpy(conf.host, value);
    }
    else if(strcmp(key, "client_id")==0)
    {
        strcpy(conf.client_id, value);
    }
    else if(strcmp(key, "user")==0)
    {
        conf.user=malloc((char)strlen(value)+1);
        strcpy(conf.user, value);
    }
    else if(strcmp(key, "password")==0)
    {
        conf.password=malloc((char)strlen(value)+1);
        strcpy(conf.password, value);
    }
    else if(strcmp(key, "port")==0)
    {
        errno=0;
        nvalue=strtol(value, NULL, 10);
        if(errno==0)
            conf.port=nvalue;
    }
    else if(strcmp(key, "tls")==0)
    {
        conf.tls = is_true(value);
#ifdef USE_MOSQUITTO
        conf.tls = 0;
#endif
    }
    else if(strcmp(key, "keepalive")==0)
    {
        errno=0;
        nvalue=strtol(value, NULL, 10);
        if(errno==0)
            conf.keepalive=nvalue;
    }
    else if(strcmp(key, "qos")==0)
    {
        errno=0;
        nvalue=strtol(value, NULL, 10);
        if(errno==0)
            conf.qos=nvalue;
    }
    else if(strcmp(key, "retain_birth_will")==0)
    {
        conf.retain_birth_will = is_true(value);
    }
    else if(strcmp(key, "retain_motion")==0)
    {
        conf.retain_motion = is_true(value);
    }
    else if(strcmp(key, "retain_motion_image")==0)
    {
        conf.retain_motion_image = is_true(value);
    }
    else if(strcmp(key, "retain_motion_files")==0)
    {
        conf.retain_motion_files = is_true(value);
    }
    else if(strcmp(key, "retain_sound_detection")==0)
    {
        conf.retain_sound_detection = is_true(value);
    }
    else if(strcmp(key, "retain_ai_detection")==0)
    {
        conf.retain_ai_detection = is_true(value);
    }
    else if(strcmp(key, "prefix")==0)
    {
        conf.mqtt_prefix=malloc((char)strlen(value)+1);
        strcpy(conf.mqtt_prefix, value);
        mqttv4_conf.mqtt_prefix=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.mqtt_prefix, value);

        mqttv4_conf.mqtt_prefix_stat=malloc((char)strlen(value)+1+5);
        sprintf(mqttv4_conf.mqtt_prefix_stat, "%s/stat", value);
    }
    else if(strcmp(key, "topic_birth_will")==0)
    {
        conf.topic_birth_will=malloc((char)strlen(value)+1);
        strcpy(conf.topic_birth_will, value);
        mqttv4_conf.topic_birth_will=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.topic_birth_will, value);
    }
    else if(strcmp(key, "topic_motion")==0)
    {
        mqttv4_conf.topic_motion=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.topic_motion, value);
    }
    else if(strcmp(key, "topic_motion_image")==0)
    {
        mqttv4_conf.topic_motion_image=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.topic_motion_image, value);
    }
    else if(strcmp(key, "motion_image_delay")==0)
    {
        mqttv4_conf.motion_image_delay=strtod(value, NULL);
    }
    else if(strcmp(key, "topic_motion_files")==0)
    {
        mqttv4_conf.topic_motion_files=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.topic_motion_files, value);
    }
    else if(strcmp(key, "topic_baby_crying")==0)
    {
        mqttv4_conf.topic_baby_crying=strdup(value);
    }
    else if(strcmp(key, "topic_ai_person")==0)
    {
        mqttv4_conf.topic_ai_person=strdup(value);
    }
    else if(strcmp(key, "topic_ai_animal")==0)
    {
        mqttv4_conf.topic_ai_animal=strdup(value);
    }
    else if(strcmp(key, "topic_ai_vehicle")==0)
    {
        mqttv4_conf.topic_ai_vehicle=strdup(value);
    }
    else if(strcmp(key, "ai_person_detection_stop_msg")==0)
    {
        mqttv4_conf.ai_person_detection_stop_msg=strdup(value);
    }
    else if(strcmp(key, "ai_animal_detection_stop_msg")==0)
    {
        mqttv4_conf.ai_animal_detection_stop_msg=strdup(value);
    }
    else if(strcmp(key, "ai_vehicle_detection_stop_msg")==0)
    {
        mqttv4_conf.ai_vehicle_detection_stop_msg=strdup(value);
    }
    else if(strcmp(key, "baby_crying_stop_msg")==0)
    {
        mqttv4_conf.baby_crying_stop_msg=strdup(value);
    }
    else if(strcmp(key, "sound_detection_stop_msg")==0)
    {
        mqttv4_conf.sound_detection_stop_msg=strdup(value);
    }
    else if(strcmp(key, "topic_sound_detection")==0)
    {
        mqttv4_conf.topic_sound_detection=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.topic_sound_detection, value);
    }
    else if(strcmp(key, "birth_msg")==0)
    {
        conf.birth_msg=malloc((char)strlen(value)+1);
        strcpy(conf.birth_msg, value);
        mqttv4_conf.birth_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.birth_msg, value);
    }
    else if(strcmp(key, "will_msg")==0)
    {
        conf.will_msg=malloc((char)strlen(value)+1);
        strcpy(conf.will_msg, value);
        mqttv4_conf.will_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.will_msg, value);
    }
    else if(strcmp(key, "motion_start_msg")==0)
    {
        mqttv4_conf.motion_start_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.motion_start_msg, value);
    }
    else if(strcmp(key, "motion_stop_msg")==0)
    {
        mqttv4_conf.motion_stop_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.motion_stop_msg, value);
    }
    else if(strcmp(key, "ai_person_detection_msg")==0)
    {
        mqttv4_conf.ai_person_detection_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.ai_person_detection_msg, value);
    }
    else if(strcmp(key, "ai_vehicle_detection_msg")==0)
    {
        mqttv4_conf.ai_vehicle_detection_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.ai_vehicle_detection_msg, value);
    }
    else if(strcmp(key, "ai_animal_detection_msg")==0)
    {
        mqttv4_conf.ai_animal_detection_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.ai_animal_detection_msg, value);
    }
    else if(strcmp(key, "baby_crying_msg")==0)
    {
        mqttv4_conf.baby_crying_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.baby_crying_msg, value);
    }
    else if(strcmp(key, "sound_detection_msg")==0)
    {
        mqttv4_conf.sound_detection_msg=malloc((char)strlen(value)+1);
        strcpy(mqttv4_conf.sound_detection_msg, value);
    }
    else
    {
        fprintf(stderr, "key: %s | value: %s\n", key, value);
        fprintf(stderr, "Unrecognized config line, ignore it\n");
    }
}

static void init_mqttv4_config()
{
    // Setting conf vars to NULL
    mqttv4_conf.mqtt_prefix=NULL;
    mqttv4_conf.topic_birth_will=NULL;
    mqttv4_conf.topic_motion=NULL;
    mqttv4_conf.topic_motion_image=NULL;
    mqttv4_conf.motion_image_delay=0.5;
    mqttv4_conf.topic_motion_files=NULL;
    mqttv4_conf.topic_sound_detection=NULL;
    mqttv4_conf.topic_baby_crying=NULL;
    mqttv4_conf.topic_ai_person=NULL;
    mqttv4_conf.topic_ai_animal=NULL;
    mqttv4_conf.topic_ai_vehicle=NULL;
    mqttv4_conf.birth_msg=NULL;
    mqttv4_conf.will_msg=NULL;
    mqttv4_conf.motion_start_msg=NULL;
    mqttv4_conf.motion_stop_msg=NULL;
    mqttv4_conf.ai_person_detection_msg=NULL;
    mqttv4_conf.ai_vehicle_detection_msg=NULL;
    mqttv4_conf.ai_animal_detection_msg=NULL;
    mqttv4_conf.baby_crying_msg=NULL;
    mqttv4_conf.sound_detection_msg=NULL;
    mqttv4_conf.baby_crying_stop_msg=NULL;
    mqttv4_conf.sound_detection_stop_msg=NULL;
    mqttv4_conf.ai_person_detection_stop_msg=NULL;
    mqttv4_conf.ai_animal_detection_stop_msg=NULL;
    mqttv4_conf.ai_vehicle_detection_stop_msg=NULL;

    if(avd_settings_read("network_services", &handle_network_services)!=0 ||
       avd_settings_read("mqtt", &handle_config)!=0)
    {
        fprintf(stderr, "Cannot read the settings (system.json). Skipping.\n");
        return;
    }

    // Setting default for all char* vars
    if(conf.mqtt_prefix == NULL)
    {
        conf.mqtt_prefix=malloc((char)strlen("yicam")+1);
        strcpy(conf.mqtt_prefix, "yicam");
    }
    if(mqttv4_conf.mqtt_prefix == NULL)
    {
        mqttv4_conf.mqtt_prefix=malloc((char)strlen("yicam")+1);
        strcpy(mqttv4_conf.mqtt_prefix, "yicam");
        mqttv4_conf.mqtt_prefix_stat=malloc((char)strlen("yicam/stat")+1);
        strcpy(mqttv4_conf.mqtt_prefix_stat, "yicam/stat");
    }
    if(conf.topic_birth_will == NULL)
    {
        conf.topic_birth_will=malloc((char)strlen(EMPTY_TOPIC)+1);
        strcpy(conf.topic_birth_will, EMPTY_TOPIC);
    }
    if(mqttv4_conf.topic_birth_will == NULL)
    {
        mqttv4_conf.topic_birth_will=malloc((char)strlen(EMPTY_TOPIC)+1);
        strcpy(mqttv4_conf.topic_birth_will, EMPTY_TOPIC);
    }
    if(mqttv4_conf.topic_motion == NULL)
    {
        mqttv4_conf.topic_motion=malloc((char)strlen(EMPTY_TOPIC)+1);
        strcpy(mqttv4_conf.topic_motion, EMPTY_TOPIC);
    }
    if(mqttv4_conf.topic_motion_image == NULL)
    {
        mqttv4_conf.topic_motion_image=malloc((char)strlen(EMPTY_TOPIC)+1);
        strcpy(mqttv4_conf.topic_motion_image, EMPTY_TOPIC);
    }
    if(mqttv4_conf.topic_motion_files == NULL)
    {
        mqttv4_conf.topic_motion_files=malloc((char)strlen(EMPTY_TOPIC)+1);
        strcpy(mqttv4_conf.topic_motion_files, EMPTY_TOPIC);
    }
    if(mqttv4_conf.topic_sound_detection == NULL)
    {
        mqttv4_conf.topic_sound_detection=malloc((char)strlen(EMPTY_TOPIC)+1);
        strcpy(mqttv4_conf.topic_sound_detection, EMPTY_TOPIC);
    }
    if(conf.birth_msg == NULL)
    {
        conf.birth_msg=malloc((char)strlen("online")+1);
        strcpy(conf.birth_msg, "online");
    }
    if(mqttv4_conf.birth_msg == NULL)
    {
        mqttv4_conf.birth_msg=malloc((char)strlen("online")+1);
        strcpy(mqttv4_conf.birth_msg, "online");
    }
    if(conf.will_msg == NULL)
    {
        conf.will_msg=malloc((char)strlen("offline")+1);
        strcpy(conf.will_msg, "offline");
    }
    if(mqttv4_conf.will_msg == NULL)
    {
        mqttv4_conf.will_msg=malloc((char)strlen("offline")+1);
        strcpy(mqttv4_conf.will_msg, "offline");
    }
    if(mqttv4_conf.motion_start_msg == NULL)
    {
        mqttv4_conf.motion_start_msg=malloc((char)strlen("motion_start")+1);
        strcpy(mqttv4_conf.motion_start_msg, "motion_start");
    }
    if(mqttv4_conf.motion_stop_msg == NULL)
    {
        mqttv4_conf.motion_stop_msg=malloc((char)strlen("motion_stop")+1);
        strcpy(mqttv4_conf.motion_stop_msg, "motion_stop");
    }
    if(mqttv4_conf.ai_person_detection_msg == NULL)
    {
        mqttv4_conf.ai_person_detection_msg=malloc((char)strlen("person")+1);
        strcpy(mqttv4_conf.ai_person_detection_msg, "person");
    }
    if(mqttv4_conf.ai_vehicle_detection_msg == NULL)
    {
        mqttv4_conf.ai_vehicle_detection_msg=malloc((char)strlen("vehicle")+1);
        strcpy(mqttv4_conf.ai_vehicle_detection_msg, "vehicle");
    }
    if(mqttv4_conf.ai_animal_detection_msg == NULL)
    {
        mqttv4_conf.ai_animal_detection_msg=malloc((char)strlen("animal")+1);
        strcpy(mqttv4_conf.ai_animal_detection_msg, "animal");
    }
    if(mqttv4_conf.baby_crying_msg == NULL)
    {
        mqttv4_conf.baby_crying_msg=malloc((char)strlen("crying")+1);
        strcpy(mqttv4_conf.baby_crying_msg, "crying");
    }
    if(mqttv4_conf.sound_detection_msg == NULL)
    {
        mqttv4_conf.sound_detection_msg=malloc((char)strlen("sound")+1);
        strcpy(mqttv4_conf.sound_detection_msg, "sound");
    }
    if(mqttv4_conf.topic_baby_crying == NULL)
        mqttv4_conf.topic_baby_crying=strdup("baby_crying");
    if(mqttv4_conf.baby_crying_stop_msg == NULL)
        mqttv4_conf.baby_crying_stop_msg=strdup("crying_stop");
    if(mqttv4_conf.sound_detection_stop_msg == NULL)
        mqttv4_conf.sound_detection_stop_msg=strdup("sound_stop");
    if(mqttv4_conf.topic_ai_person == NULL)
        mqttv4_conf.topic_ai_person=strdup("ai_person");
    if(mqttv4_conf.topic_ai_animal == NULL)
        mqttv4_conf.topic_ai_animal=strdup("ai_animal");
    if(mqttv4_conf.topic_ai_vehicle == NULL)
        mqttv4_conf.topic_ai_vehicle=strdup("ai_vehicle");
    if(mqttv4_conf.ai_person_detection_stop_msg == NULL)
        mqttv4_conf.ai_person_detection_stop_msg=strdup("person_stop");
    if(mqttv4_conf.ai_animal_detection_stop_msg == NULL)
        mqttv4_conf.ai_animal_detection_stop_msg=strdup("animal_stop");
    if(mqttv4_conf.ai_vehicle_detection_stop_msg == NULL)
        mqttv4_conf.ai_vehicle_detection_stop_msg=strdup("vehicle_stop");
}
