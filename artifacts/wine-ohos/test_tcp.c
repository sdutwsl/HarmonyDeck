#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>

int main() {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = inet_addr("127.0.0.1");
    sin.sin_port = htons(8345);
    if (connect(s, (struct sockaddr *)&sin, sizeof(sin)) == 0) {
        printf("TCP_CONNECT_SUCCESS: Connected to 127.0.0.1:8345!\n");
        close(s);
        return 0;
    } else {
        perror("connect");
        return 1;
    }
}
