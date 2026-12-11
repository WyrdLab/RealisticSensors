# The Windows half of rs_client's relay (rs_client/relay.py). Run by Windows PowerShell 5.1, which every Windows
# machine has, started from WSL through interop with this text as an -EncodedCommand (so no script file, path or
# execution policy is involved). relay.py puts "$Port = <RS's RPC port>" in front of it.
#
# It posts to http://127.0.0.1:$Port/rpc, which no firewall rule touches, so RS can keep its loopback bind.
# One request per line on stdin:   <base64 "Name: value" header lines>`t<base64 body>
# One answer per line on stdout:   <HTTP status>`t<base64 Content-Type>`t<base64 body>
#                                  status 0 when the request failed; the body is then the error text.
# It ends when stdin closes: when relay.py closes it, or when the WSL process that started it is gone.

Add-Type -AssemblyName System.Net.Http
$client = [System.Net.Http.HttpClient]::new()
# No timeout of its own: a request waits as long as the engine takes (an RPC's worst case can be minutes, rs_client
# core.method_timeout_s). A client that gives up does not stop it; what ends it is relay.py closing (it closes this
# process's stdin, then kills it after a second), or the engine going away.
$client.Timeout = [System.Threading.Timeout]::InfiniteTimeSpan
$url = "http://127.0.0.1:$Port/rpc"
$utf8 = [System.Text.Encoding]::UTF8
$stdin = [Console]::In
$stdout = [Console]::Out

while ($null -ne ($line = $stdin.ReadLine())) {
    try {
        $parts = $line.Split("`t")
        $request = [System.Net.Http.HttpRequestMessage]::new([System.Net.Http.HttpMethod]::Post, $url)
        $request.Content = [System.Net.Http.ByteArrayContent]::new([Convert]::FromBase64String($parts[1]))
        foreach ($header in $utf8.GetString([Convert]::FromBase64String($parts[0])).Split("`n")) {
            $colon = $header.IndexOf(':')
            if ($colon -lt 1) { continue }
            $name = $header.Substring(0, $colon).Trim()
            $value = $header.Substring($colon + 1).Trim()
            if ($name -ieq 'Content-Type') {
                [void]$request.Content.Headers.TryAddWithoutValidation($name, $value)
            } else {
                [void]$request.Headers.TryAddWithoutValidation($name, $value)
            }
        }
        $response = $client.SendAsync($request).GetAwaiter().GetResult()
        $body = $response.Content.ReadAsByteArrayAsync().GetAwaiter().GetResult()
        $type = ''
        if ($response.Content.Headers.ContentType) { $type = $response.Content.Headers.ContentType.ToString() }
        $stdout.WriteLine("$([int]$response.StatusCode)`t$([Convert]::ToBase64String($utf8.GetBytes($type)))`t$([Convert]::ToBase64String($body))")
    } catch {
        $stdout.WriteLine("0`t`t$([Convert]::ToBase64String($utf8.GetBytes($_.Exception.GetBaseException().Message)))")
    }
    $stdout.Flush()
}
