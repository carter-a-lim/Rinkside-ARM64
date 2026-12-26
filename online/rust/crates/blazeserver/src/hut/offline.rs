//! The daily limit on offline games' coins (hut-config.yml `OfflineCoinsPerDay`): the client works out an offline
//! game's coins and nobody else saw the game, so a macro could earn without end. What a club was paid today is its
//! hut_tournaments row of tournament_type OFFLINE_ROW, "<day>:<coins>", days as in daily.rs (UTC). The row is locked
//! while a game is paid and written in the same transaction as the coins, so either Blaze slot counts the same.

use super::{Hut, R};
use crate::args;
use crate::db::Q;

pub const OFFLINE_ROW: i32 = 12;

fn today() -> i64 {
    super::now() as i64 / 86_400
}

/// The coins paid on day `today`; another day's row, or one that cannot be read, is 0.
fn paid_on(row: Option<&str>, today: i64) -> i64 {
    row.and_then(|s| s.split_once(':')).filter(|(d, _)| d.parse() == Ok(today)).and_then(|(_, c)| c.parse().ok()).unwrap_or(0)
}

const READ: &str = "SELECT convert_from(tournament_data, 'UTF8') FROM hut_tournaments WHERE user_id = $1::bigint AND tournament_type = $2::int";

impl Hut {
    /// What offline games can still pay the club today; None without a limit.
    pub async fn offline_left(&self, user: i64) -> R<Option<i64>> {
        let limit = self.files.offline_coins_per_day as i64;
        if limit <= 0 {
            return Ok(None);
        }
        let row = self.db.rows(READ, args![user, OFFLINE_ROW]).await?.first().and_then(|r| r.get::<_, Option<String>>(0));
        Ok(Some((limit - paid_on(row.as_deref(), today())).max(0)))
    }

    /// Pays an offline game's coins, at most what the day has left: the coins paid.
    pub async fn deposit_offline(&self, user: i64, coins: i32) -> R<i32> {
        let limit = self.files.offline_coins_per_day as i64;
        if limit <= 0 || coins <= 0 {
            self.deposit(user, coins).await?;
            return Ok(coins);
        }
        let today = today();
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        tx.exec("INSERT INTO hut_tournaments (user_id, tournament_type, tournament_data) \
            VALUES ($1::bigint, $2::int, convert_to('0:0', 'UTF8')) ON CONFLICT (user_id, tournament_type) DO NOTHING", args![user, OFFLINE_ROW]).await?;
        let row = tx.rows(&format!("{READ} FOR UPDATE"), args![user, OFFLINE_ROW]).await?.first().and_then(|r| r.get::<_, Option<String>>(0));
        let paid = paid_on(row.as_deref(), today);
        let coins = (coins as i64).min(limit - paid).max(0) as i32;
        if coins == 0 || !self.deposit_on(&tx, user, coins).await? {
            return Ok(0); // rolled back
        }
        tx.exec("UPDATE hut_tournaments SET tournament_data = convert_to($3, 'UTF8') WHERE user_id = $1::bigint AND tournament_type = $2::int",
            args![user, OFFLINE_ROW, format!("{today}:{}", paid + coins as i64)]).await?;
        tx.commit().await?;
        Ok(coins)
    }
}
