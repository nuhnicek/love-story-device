#include "transport.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/socket_ncs.h>
#include <zephyr/net/tls_credentials.h>

LOG_MODULE_REGISTER(keychain_transport, LOG_LEVEL_INF);

#define KC_HANDSHAKE_TIMEOUT_MS 15000
#define KC_SEND_POLL_MS 5000

static const unsigned char ca_cert[] = {
	#include "ca_cert.pem.inc"
};

BUILD_ASSERT(sizeof(ca_cert) > 0U && sizeof(ca_cert) < 4096U,
	     "CA certificate has an unexpected size");

static void log_relay_error(const struct kc_frame *frame)
{
	uint8_t code = 0U;
	const uint8_t *message = NULL;
	size_t message_len = 0U;
	char text[KC_PROTOCOL_MAX_ERROR_MESSAGE + 1U];

	if (kc_frame_error_info(frame, &code, &message, &message_len) != KC_PROTO_OK) {
		LOG_WRN("relay sent a malformed ERROR frame");
		return;
	}
	if (message_len > KC_PROTOCOL_MAX_ERROR_MESSAGE) {
		message_len = KC_PROTOCOL_MAX_ERROR_MESSAGE;
	}
	memcpy(text, message, message_len);
	text[message_len] = '\0';
	LOG_WRN("relay ERROR code=%u: %s", (unsigned int)code, text);
}

int kc_transport_init(void)
{
	int err = tls_credential_add(KC_TLS_SEC_TAG, TLS_CREDENTIAL_CA_CERTIFICATE,
				     ca_cert, sizeof(ca_cert));

	if (err != 0 && err != -EEXIST) {
		LOG_ERR("registering relay CA certificate failed: %d", err);
		return err;
	}
	return 0;
}

static void reset_stream(struct kc_transport *transport)
{
	kc_stream_init(&transport->stream);
	transport->rx_offset = 0U;
	transport->rx_len = 0U;
}

void kc_transport_close(struct kc_transport *transport)
{
	if (transport == NULL) {
		return;
	}
	if (transport->fd >= 0) {
		(void)zsock_close(transport->fd);
	}
	transport->fd = -1;
	transport->connected = false;
	reset_stream(transport);
}

static int tls_configure(int fd)
{
	int verify = ZSOCK_TLS_PEER_VERIFY_REQUIRED;
	const sec_tag_t tags[] = { KC_TLS_SEC_TAG };
	int err;

	err = zsock_setsockopt(fd, ZSOCK_SOL_TLS, ZSOCK_TLS_PEER_VERIFY,
			       &verify, sizeof(verify));
	if (err < 0) {
		return -errno;
	}
	err = zsock_setsockopt(fd, ZSOCK_SOL_TLS, ZSOCK_TLS_SEC_TAG_LIST,
			       tags, sizeof(tags));
	if (err < 0) {
		return -errno;
	}
	err = zsock_setsockopt(fd, ZSOCK_SOL_TLS, ZSOCK_TLS_HOSTNAME,
			       CONFIG_KEYCHAIN_TLS_HOSTNAME,
			       sizeof(CONFIG_KEYCHAIN_TLS_HOSTNAME) - 1U);
	if (err < 0) {
		return -errno;
	}
	return 0;
}

static int next_frame(struct kc_transport *transport, struct kc_frame *out)
{
	while (transport->rx_offset < transport->rx_len) {
		size_t consumed = 0U;
		enum kc_protocol_status status = kc_stream_push(
			&transport->stream, transport->rx_buf + transport->rx_offset,
			transport->rx_len - transport->rx_offset, out, &consumed);

		transport->rx_offset += consumed;
		if (status == KC_PROTO_FRAME) {
			if (transport->rx_offset == transport->rx_len) {
				transport->rx_offset = 0U;
				transport->rx_len = 0U;
			}
			return 1;
		}
		if (status != KC_PROTO_NEED_MORE) {
			LOG_WRN("protocol parse failed: %s",
				kc_protocol_status_name(status));
			reset_stream(transport);
			return -EPROTO;
		}
		if (consumed == 0U) {
			break;
		}
	}
	if (transport->rx_offset == transport->rx_len) {
		transport->rx_offset = 0U;
		transport->rx_len = 0U;
	}
	return 0;
}

static int fill_rx(struct kc_transport *transport, int timeout_ms)
{
	struct zsock_pollfd pfd = {
		.fd = transport->fd,
		.events = ZSOCK_POLLIN,
		.revents = 0,
	};
	int rc = zsock_poll(&pfd, 1, timeout_ms);

	if (rc < 0) {
		if (errno == EINTR) {
			return 0;
		}
		return -errno;
	}
	if (rc == 0) {
		return 0;
	}
	if ((pfd.revents & (ZSOCK_POLLERR | ZSOCK_POLLNVAL)) != 0) {
		return -ECONNRESET;
	}
	if ((pfd.revents & ZSOCK_POLLIN) != 0) {
		ssize_t received = zsock_recv(transport->fd, transport->rx_buf,
					       sizeof(transport->rx_buf),
					       ZSOCK_MSG_DONTWAIT);

		if (received > 0) {
			transport->rx_offset = 0U;
			transport->rx_len = (size_t)received;
			return 1;
		}
		if (received == 0) {
			return -ECONNRESET;
		}
		if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
			return 0;
		}
		return -errno;
	}
	if ((pfd.revents & ZSOCK_POLLHUP) != 0) {
		return -ECONNRESET;
	}
	return 0;
}

static int wait_for_frame(struct kc_transport *transport, int timeout_ms,
			  struct kc_frame *out)
{
	int64_t deadline = k_uptime_get() + (int64_t)timeout_ms;

	for (;;) {
		int parsed = next_frame(transport, out);
		int64_t remaining;
		int wait_ms;
		int filled;

		if (parsed != 0) {
			return parsed;
		}
		remaining = deadline - k_uptime_get();
		wait_ms = remaining > 0 ? (int)MIN(remaining, (int64_t)INT_MAX) : 0;
		filled = fill_rx(transport, wait_ms);
		if (filled < 0) {
			return filled;
		}
		if (filled == 0) {
			return 0;
		}
	}
}

static int send_all(struct kc_transport *transport, const uint8_t *data, size_t len)
{
	size_t sent = 0U;

	while (sent < len) {
		ssize_t written = zsock_send(transport->fd, data + sent, len - sent, 0);

		if (written > 0) {
			sent += (size_t)written;
			continue;
		}
		if (written == 0) {
			return -ECONNRESET;
		}
		if (errno == EINTR) {
			continue;
		}
		if (errno == EAGAIN || errno == EWOULDBLOCK) {
			struct zsock_pollfd pfd = {
				.fd = transport->fd,
				.events = ZSOCK_POLLOUT,
				.revents = 0,
			};
			int rc = zsock_poll(&pfd, 1, KC_SEND_POLL_MS);

			if (rc > 0) {
				continue;
			}
			if (rc == 0) {
				return -ETIMEDOUT;
			}
			if (errno == EINTR) {
				continue;
			}
			return -errno;
		}
		return -errno;
	}
	return 0;
}

static int send_frame(struct kc_transport *transport, const struct kc_frame *frame)
{
	uint8_t wire[KC_PROTOCOL_HEADER_SIZE + KC_TOKEN_SIZE];
	size_t written = 0U;
	enum kc_protocol_status status;

	status = kc_frame_encode(frame, wire, sizeof(wire), &written);
	if (status != KC_PROTO_OK) {
		return -EINVAL;
	}
	return send_all(transport, wire, written);
}

int kc_transport_connect(struct kc_transport *transport, const struct kc_identity *identity)
{
	struct zsock_addrinfo hints = { 0 };
	struct zsock_addrinfo *result = NULL;
	char port[6];
	int fd;
	int err;
	int64_t deadline;
	struct kc_frame hello;

	if (transport == NULL || identity == NULL) {
		return -EINVAL;
	}

	kc_transport_close(transport);

	(void)snprintf(port, sizeof(port), "%u", (unsigned int)CONFIG_KEYCHAIN_RELAY_PORT);
	hints.ai_family = NET_AF_INET;
	hints.ai_socktype = NET_SOCK_STREAM;
	hints.ai_flags = ZSOCK_AI_NUMERICSERV;

	err = zsock_getaddrinfo(CONFIG_KEYCHAIN_RELAY_HOST, port, &hints, &result);
	if (err != 0) {
		LOG_WRN("DNS lookup failed for %s: %s", CONFIG_KEYCHAIN_RELAY_HOST,
			zsock_gai_strerror(err));
		return -EHOSTUNREACH;
	}
	if (result == NULL || result->ai_addr == NULL) {
		if (result != NULL) {
			zsock_freeaddrinfo(result);
		}
		return -EHOSTUNREACH;
	}

	fd = zsock_socket(result->ai_family, NET_SOCK_STREAM | SOCK_NATIVE_TLS,
			  NET_IPPROTO_TLS_1_3);
	if (fd < 0) {
		err = -errno;
		zsock_freeaddrinfo(result);
		LOG_WRN("creating TLS socket failed: %d", err);
		return err;
	}

	err = tls_configure(fd);
	if (err != 0) {
		(void)zsock_close(fd);
		zsock_freeaddrinfo(result);
		LOG_WRN("configuring TLS failed: %d", err);
		return err;
	}

	err = zsock_connect(fd, result->ai_addr, result->ai_addrlen);
	if (err < 0) {
		err = -errno;
		(void)zsock_close(fd);
		zsock_freeaddrinfo(result);
		LOG_WRN("TLS connect failed: %d", err);
		return err;
	}
	zsock_freeaddrinfo(result);

	transport->fd = fd;
	transport->connected = false;

	memset(&hello, 0, sizeof(hello));
	hello.version = KC_PROTOCOL_VERSION;
	hello.type = KC_TYPE_HELLO;
	memcpy(hello.device_id, identity->device_id, KC_ID_SIZE);
	memcpy(hello.group_id, identity->group_id, KC_ID_SIZE);
	hello.payload = identity->token;
	hello.payload_len = KC_TOKEN_SIZE;

	err = send_frame(transport, &hello);
	if (err != 0) {
		LOG_WRN("sending HELLO failed: %d", err);
		goto fail;
	}

	deadline = k_uptime_get() + KC_HANDSHAKE_TIMEOUT_MS;
	for (;;) {
		struct kc_frame reply;
		int64_t remaining = deadline - k_uptime_get();
		int rc;

		if (remaining <= 0) {
			err = -ETIMEDOUT;
			LOG_WRN("relay HELLO reply timed out");
			goto fail;
		}

		rc = wait_for_frame(transport, (int)MIN(remaining, (int64_t)INT_MAX), &reply);
		if (rc < 0) {
			err = rc;
			LOG_WRN("reading HELLO reply failed: %d", err);
			goto fail;
		}
		if (rc == 0) {
			err = -ETIMEDOUT;
			LOG_WRN("relay HELLO reply timed out");
			goto fail;
		}
		if (reply.type == KC_TYPE_ERROR) {
			log_relay_error(&reply);
			err = -EACCES;
			goto fail;
		}
		if (reply.type != KC_TYPE_HELLO_OK ||
		    !kc_bytes_equal(reply.device_id, identity->device_id, KC_ID_SIZE) ||
		    !kc_bytes_equal(reply.group_id, identity->group_id, KC_ID_SIZE)) {
			LOG_WRN("invalid HELLO reply type=%u", (unsigned int)reply.type);
			err = -EPROTO;
			goto fail;
		}

		transport->connected = true;
		LOG_INF("connected to relay %s:%u", CONFIG_KEYCHAIN_RELAY_HOST,
			(unsigned int)CONFIG_KEYCHAIN_RELAY_PORT);
		return 0;
	}

fail:
	if (transport->fd >= 0) {
		(void)zsock_close(transport->fd);
	}
	transport->fd = -1;
	transport->connected = false;
	reset_stream(transport);
	return err;
}

int kc_transport_send(struct kc_transport *transport, const struct kc_identity *identity,
		      enum kc_frame_type type, uint64_t session, uint32_t seq)
{
	struct kc_frame frame;

	if (transport == NULL || identity == NULL) {
		return -EINVAL;
	}
	if (!transport->connected) {
		return -ENOTCONN;
	}
	if (type != KC_TYPE_PRESSED && type != KC_TYPE_RELEASED &&
	    type != KC_TYPE_KEEPALIVE) {
		return -EINVAL;
	}

	memset(&frame, 0, sizeof(frame));
	frame.version = KC_PROTOCOL_VERSION;
	frame.type = (uint8_t)type;
	frame.seq = seq;
	frame.session = session;
	memcpy(frame.device_id, identity->device_id, KC_ID_SIZE);
	memcpy(frame.group_id, identity->group_id, KC_ID_SIZE);
	return send_frame(transport, &frame);
}

int kc_transport_poll(struct kc_transport *transport, int timeout_ms, struct kc_frame *out)
{
	if (transport == NULL || out == NULL) {
		return -EINVAL;
	}
	if (!transport->connected) {
		return -ENOTCONN;
	}
	if (timeout_ms < 0) {
		timeout_ms = 0;
	}
	return wait_for_frame(transport, timeout_ms, out);
}
